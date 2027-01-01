package reverseengineering

import (
	"bytes"
	"context"
	"errors"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"syscall"
	"time"
)

// DisassembleRequest is the provider-neutral contract for deep static
// disassembly or decompilation via a configured read-only backend.
type DisassembleRequest struct {
	Path      string
	Symbol    string
	Section   string
	Mode      string // "disassemble" (static read-only)
	Timeout   time.Duration
	MaxOutput int64
}

// DisassembleResult carries bounded static output and engine provenance.
type DisassembleResult struct {
	Engine    string
	Output    string
	Truncated bool
}

// ExternalBackend abstracts an optional read-only native analysis engine
// (e.g. objdump, rizin in read-only mode, or a configured headless decompiler).
type ExternalBackend interface {
	Name() string
	Run(ctx context.Context, req DisassembleRequest) (DisassembleResult, *ErrorDetail)
}

// StaticExecBackend executes one explicitly configured read-only local binary
// (selected via AIMEE_RE_BACKEND_KIND and AIMEE_RE_BACKEND_BIN) with bounded
// stdout/stderr capture and explicit ProviderOutcome classification.
type StaticExecBackend struct {
	Kind string // "objdump" | "rizin"
	Bin  string
}

func NewBackendFromEnv() ExternalBackend {
	bin := strings.TrimSpace(os.Getenv("AIMEE_RE_BACKEND_BIN"))
	kind := strings.ToLower(strings.TrimSpace(os.Getenv("AIMEE_RE_BACKEND_KIND")))
	if bin == "" {
		return nil
	}
	if kind == "" {
		base := strings.ToLower(filepath.Base(bin))
		switch {
		case strings.Contains(base, "objdump"):
			kind = "objdump"
		case strings.Contains(base, "rizin"), strings.Contains(base, "r2"):
			kind = "rizin"
		default:
			kind = "objdump"
		}
	}
	return &StaticExecBackend{Kind: kind, Bin: bin}
}

func (b *StaticExecBackend) Name() string {
	return b.Kind
}

func (b *StaticExecBackend) Run(ctx context.Context, req DisassembleRequest) (DisassembleResult, *ErrorDetail) {
	if b.Bin == "" {
		return DisassembleResult{}, prerequisiteUnavailableError(
			"re.disassemble",
			"backend_unconfigured",
			"no static disassembly backend is configured",
			"Ask the user whether to configure a local read-only disassembler (set AIMEE_RE_BACKEND_BIN to objdump or rizin and AIMEE_RE_BACKEND_KIND=objdump|rizin). Built-in static inspection (re.inspect, re.binary, re.hardening, re.imports, re.exports, re.strings, re.go_binary, re.archive, re.model_artifact) works without an external backend.",
		)
	}

	var args []string
	switch b.Kind {
	case "objdump":
		args = []string{"-d", "-C"}
		if req.Section != "" {
			args = append(args, "-j", req.Section)
		}
		if req.Symbol != "" {
			args = append(args, "--disassemble="+req.Symbol)
		}
		args = append(args, "--", req.Path)
	case "rizin":
		// Read-only static invocation; never passes write (-w) or debug (-d).
		cmdStr := "aaa; afl"
		if req.Symbol != "" {
			cmdStr = fmt.Sprintf("aaa; pdf @ %s", sanitizeSymbolArg(req.Symbol))
		}
		args = []string{"-q", "-e", "scr.color=0", "-c", cmdStr, req.Path}
	default:
		return DisassembleResult{}, policyDeniedError(
			"re.disassemble",
			"unsupported_backend_kind",
			fmt.Sprintf("backend kind %q is not an admitted read-only static backend", b.Kind),
			"Use AIMEE_RE_BACKEND_KIND=objdump or rizin.",
		)
	}

	runCtx, cancel := context.WithTimeout(ctx, req.Timeout)
	defer cancel()

	cmd := exec.CommandContext(runCtx, b.Bin, args...)
	stdoutBuf := &boundedBuffer{limit: req.MaxOutput}
	stderrBuf := &boundedBuffer{limit: 64 * 1024}
	cmd.Stdout = stdoutBuf
	cmd.Stderr = stderrBuf

	if err := cmd.Start(); err != nil {
		return DisassembleResult{}, &ErrorDetail{
			Category:     CategoryProviderOutcome,
			Code:         "backend_launch_refused",
			Operation:    "re.disassemble",
			Message:      fmt.Sprintf("failed to launch %s (%q): %v", b.Kind, b.Bin, err),
			RetryClass:   ChangeFirst,
			Remediation:  "Verify AIMEE_RE_BACKEND_BIN points to an executable binary readable by the module process.",
			AskUserFirst: true,
			ProviderOutcome: &ProviderOutcomeDetail{
				Engine: b.Kind,
				Kind:   OutcomeLaunchRefusal,
			},
		}
	}

	waitErr := cmd.Wait()
	stderrExcerpt := strings.TrimSpace(stderrBuf.String())
	if len(stderrExcerpt) > 512 {
		stderrExcerpt = stderrExcerpt[:512]
	}

	if errors.Is(ctx.Err(), context.Canceled) {
		return DisassembleResult{}, &ErrorDetail{
			Category:    CategoryCancelled,
			Code:        "backend_cancelled",
			Operation:   "re.disassemble",
			Message:     fmt.Sprintf("%s cancelled by caller", b.Kind),
			RetryClass:  Retryable,
			Remediation: "Retry if disassembly is still required.",
			ProviderOutcome: &ProviderOutcomeDetail{
				Engine:          b.Kind,
				Kind:            OutcomeCancelled,
				StdoutTruncated: stdoutBuf.truncated,
				StderrTruncated: stderrBuf.truncated,
				StderrExcerpt:   stderrExcerpt,
			},
		}
	}
	if errors.Is(runCtx.Err(), context.DeadlineExceeded) {
		return DisassembleResult{}, &ErrorDetail{
			Category:    CategoryProviderOutcome,
			Code:        "backend_timeout",
			Operation:   "re.disassemble",
			Message:     fmt.Sprintf("%s timed out after %dms", b.Kind, req.Timeout.Milliseconds()),
			RetryClass:  ChangeFirst,
			Remediation: "Narrow the request with symbol or section, or raise backend_timeout_ms via re.settings.",
			ProviderOutcome: &ProviderOutcomeDetail{
				Engine:          b.Kind,
				Kind:            OutcomeTimeout,
				StdoutTruncated: stdoutBuf.truncated,
				StderrTruncated: stderrBuf.truncated,
				StderrExcerpt:   stderrExcerpt,
			},
		}
	}
	if waitErr != nil {
		outcome := &ProviderOutcomeDetail{
			Engine:          b.Kind,
			Kind:            OutcomeNonZeroExit,
			StdoutTruncated: stdoutBuf.truncated,
			StderrTruncated: stderrBuf.truncated,
			StderrExcerpt:   stderrExcerpt,
		}
		var exitErr *exec.ExitError
		if errors.As(waitErr, &exitErr) {
			if ws, ok := exitErr.Sys().(syscall.WaitStatus); ok && ws.Signaled() {
				outcome.Kind = OutcomeSignal
				outcome.Signal = ws.Signal().String()
			} else {
				code := exitErr.ExitCode()
				outcome.ExitCode = &code
			}
		}
		return DisassembleResult{}, &ErrorDetail{
			Category:        CategoryProviderOutcome,
			Code:            "backend_failed",
			Operation:       "re.disassemble",
			Message:         fmt.Sprintf("%s exited with error: %v", b.Kind, waitErr),
			RetryClass:      ChangeFirst,
			Remediation:     "Inspect provider_outcome.stderr_excerpt and verify the target format and requested symbol.",
			ProviderOutcome: outcome,
		}
	}

	return DisassembleResult{
		Engine:    b.Kind,
		Output:    stdoutBuf.String(),
		Truncated: stdoutBuf.truncated,
	}, nil
}

func sanitizeSymbolArg(s string) string {
	var b strings.Builder
	for _, r := range s {
		if (r >= 'a' && r <= 'z') || (r >= 'A' && r <= 'Z') || (r >= '0' && r <= '9') || r == '_' || r == '.' || r == ':' {
			b.WriteRune(r)
		}
	}
	return b.String()
}

type boundedBuffer struct {
	limit     int64
	buf       bytes.Buffer
	truncated bool
}

func (b *boundedBuffer) Write(p []byte) (int, error) {
	if b.limit <= 0 {
		b.truncated = true
		return len(p), nil
	}
	remaining := int(b.limit) - b.buf.Len()
	if remaining <= 0 {
		b.truncated = true
		return len(p), nil
	}
	if len(p) > remaining {
		_, _ = b.buf.Write(p[:remaining])
		b.truncated = true
		return len(p), nil
	}
	_, _ = b.buf.Write(p)
	return len(p), nil
}

func (b *boundedBuffer) String() string {
	return b.buf.String()
}
