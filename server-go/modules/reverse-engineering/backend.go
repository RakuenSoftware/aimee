package reverseengineering

import (
	"bytes"
	"context"
	"errors"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"strconv"
	"strings"
	"syscall"
	"time"
)

// DisassembleRequest is the provider-neutral contract for deep static
// disassembly or decompilation via a configured read-only backend.
type DisassembleRequest struct {
	Path            string
	Symbol          string
	Section         string
	Arch            string // raw binary architecture (e.g. "65816", "mips", "mips:3000", "arm", "i386:x86-64")
	Bits            int    // optional register width for rizin (e.g. 16, 32, 64)
	BaseAddr        string // optional load/VMA base address (e.g. "0xC10000")
	MaxInstructions int    // optional instruction count for raw rizin disassembly
	Mode            string // "disassemble" (static read-only)
	Timeout         time.Duration
	MaxOutput       int64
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
		if arch := sanitizeArchArg(req.Arch); arch != "" {
			if llvmMC, lerr := exec.LookPath("llvm-mc"); lerr == nil && llvmMC != "" {
				return runLLVMMCDisassemble(ctx, llvmMC, req)
			}
			args = []string{"-D", "-b", "binary", "-m", arch}
			if vma := sanitizeAddrArg(req.BaseAddr); vma != "" {
				args = append(args, "--adjust-vma="+vma)
			}
			args = append(args, "--", req.Path)
		} else {
			args = []string{"-d", "-C"}
			if req.Section != "" {
				args = append(args, "-j", req.Section)
			}
			if req.Symbol != "" {
				args = append(args, "--disassemble="+req.Symbol)
			}
			args = append(args, "--", req.Path)
		}
	case "rizin":
		// Read-only static invocation; never passes write (-w) or debug (-d).
		args = []string{"-q", "-e", "scr.color=0"}
		arch := sanitizeArchArg(req.Arch)
		if arch != "" {
			args = append(args, "-a", arch)
		}
		if req.Bits > 0 && req.Bits <= 128 {
			args = append(args, "-b", fmt.Sprintf("%d", req.Bits))
		}
		if base := sanitizeAddrArg(req.BaseAddr); base != "" {
			args = append(args, "-m", base)
		}
		cmdStr := "aaa; afl"
		if req.Symbol != "" {
			cmdStr = fmt.Sprintf("aaa; pdf @ %s", sanitizeSymbolArg(req.Symbol))
		} else if arch != "" {
			n := req.MaxInstructions
			if n <= 0 {
				n = 256
			}
			if n > 8192 {
				n = 8192
			}
			cmdStr = fmt.Sprintf("pd %d", n)
		}
		args = append(args, "-c", cmdStr, req.Path)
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

func sanitizeArchArg(s string) string {
	var b strings.Builder
	for _, r := range strings.TrimSpace(s) {
		if (r >= 'a' && r <= 'z') || (r >= 'A' && r <= 'Z') || (r >= '0' && r <= '9') || r == '_' || r == '.' || r == ':' || r == '-' {
			b.WriteRune(r)
		}
	}
	return b.String()
}

func sanitizeAddrArg(s string) string {
	var b strings.Builder
	for _, r := range strings.TrimSpace(s) {
		if (r >= '0' && r <= '9') || (r >= 'a' && r <= 'f') || (r >= 'A' && r <= 'F') || r == 'x' || r == 'X' {
			b.WriteRune(r)
		}
	}
	return b.String()
}

func llvmTripleForArch(arch string) string {
	a := strings.ToLower(sanitizeArchArg(arch))
	switch a {
	case "mipsel", "mipsle", "mips32el", "mips:3000", "r3000", "ps1", "psx":
		return "mipsel"
	case "mips", "mipsbe", "mips32":
		return "mips"
	case "mips64el", "mips64le", "ps2", "r5900":
		return "mips64el"
	case "mips64":
		return "mips64"
	case "arm", "armv7", "arm32":
		return "arm"
	case "thumb", "thumb2":
		return "thumb"
	case "arm64", "aarch64":
		return "aarch64"
	case "riscv32", "rv32":
		return "riscv32"
	case "riscv64", "rv64":
		return "riscv64"
	case "x86-64", "x86_64", "amd64", "i386:x86-64":
		return "x86_64"
	case "x86", "i386":
		return "i386"
	default:
		return a
	}
}

func annotateLLVMMCAddresses(raw string, baseAddr uint64) string {
	var out strings.Builder
	pc := baseAddr
	for _, line := range strings.Split(raw, "\n") {
		trimmed := strings.TrimSpace(line)
		if trimmed == "" || strings.HasPrefix(trimmed, ".text") {
			continue
		}
		fmt.Fprintf(&out, "0x%08x: %s\n", pc, trimmed)
		if idx := strings.Index(trimmed, "encoding: ["); idx >= 0 {
			rest := trimmed[idx+len("encoding: ["):]
			if end := strings.IndexByte(rest, ']'); end > 0 {
				inner := strings.TrimSpace(rest[:end])
				if inner != "" {
					pc += uint64(strings.Count(inner, ",") + 1)
				}
			}
		}
	}
	return out.String()
}

func runLLVMMCDisassemble(ctx context.Context, llvmMCBin string, req DisassembleRequest) (DisassembleResult, *ErrorDetail) {
	raw, err := os.ReadFile(req.Path)
	if err != nil {
		return DisassembleResult{}, targetUnavailableError(
			"re.disassemble",
			fmt.Sprintf("cannot read raw binary slice %q: %v", req.Path, err),
			"Verify the file path is readable and retry.",
		)
	}
	maxBytes := 65536
	if req.MaxInstructions > 0 && req.MaxInstructions*4 < maxBytes {
		maxBytes = req.MaxInstructions * 4
	}
	truncatedInput := false
	if len(raw) > maxBytes {
		raw = raw[:maxBytes]
		truncatedInput = true
	}

	triple := llvmTripleForArch(req.Arch)
	var hexIn strings.Builder
	hexIn.Grow(len(raw) * 5)
	stride := 16
	switch triple {
	case "mips", "mipsel", "mips64", "mips64el", "arm", "aarch64", "ppc32", "ppc64":
		stride = 4
	}
	for i := 0; i < len(raw); i++ {
		if i > 0 {
			if i%stride == 0 {
				hexIn.WriteByte('\n')
			} else {
				hexIn.WriteByte(' ')
			}
		}
		fmt.Fprintf(&hexIn, "0x%02x", raw[i])
	}
	hexIn.WriteByte('\n')

	runCtx, cancel := context.WithTimeout(ctx, req.Timeout)
	defer cancel()
	cmd := exec.CommandContext(runCtx, llvmMCBin, "--disassemble", "--triple="+triple, "--show-encoding")
	cmd.Stdin = strings.NewReader(hexIn.String())
	stdoutBuf := &boundedBuffer{limit: req.MaxOutput}
	stderrBuf := &boundedBuffer{limit: 64 * 1024}
	cmd.Stdout = stdoutBuf
	cmd.Stderr = stderrBuf

	if err := cmd.Start(); err != nil {
		return DisassembleResult{}, &ErrorDetail{
			Category:    CategoryProviderOutcome,
			Code:        "backend_launch_refused",
			Operation:   "re.disassemble",
			Message:     fmt.Sprintf("failed to launch llvm-mc (%q): %v", llvmMCBin, err),
			RetryClass:  ChangeFirst,
			Remediation: "Verify llvm-mc is executable on PATH or install rizin.",
			ProviderOutcome: &ProviderOutcomeDetail{
				Engine: "llvm-mc",
				Kind:   OutcomeLaunchRefusal,
			},
		}
	}
	waitErr := cmd.Wait()
	stderrExcerpt := strings.TrimSpace(stderrBuf.String())
	if len(stderrExcerpt) > 512 {
		stderrExcerpt = stderrExcerpt[:512]
	}
	if waitErr != nil && stdoutBuf.buf.Len() == 0 {
		return DisassembleResult{}, &ErrorDetail{
			Category:    CategoryProviderOutcome,
			Code:        "backend_failed",
			Operation:   "re.disassemble",
			Message:     fmt.Sprintf("llvm-mc failed for arch %q (triple=%s): %v", req.Arch, triple, waitErr),
			RetryClass:  ChangeFirst,
			Remediation: "Verify arch matches an LLVM target (e.g. mipsel, mips, arm, aarch64, riscv32, x86_64) or install rizin for retro ISAs such as 65816.",
			ProviderOutcome: &ProviderOutcomeDetail{
				Engine:          "llvm-mc",
				Kind:            OutcomeNonZeroExit,
				StderrTruncated: stderrBuf.truncated,
				StderrExcerpt:   stderrExcerpt,
			},
		}
	}

	var baseAddr uint64
	if cleaned := sanitizeAddrArg(req.BaseAddr); cleaned != "" {
		if parsed, perr := strconv.ParseUint(cleaned, 0, 64); perr == nil {
			baseAddr = parsed
		}
	}
	annotated := annotateLLVMMCAddresses(stdoutBuf.String(), baseAddr)
	return DisassembleResult{
		Engine:    "llvm-mc:" + triple,
		Output:    annotated,
		Truncated: stdoutBuf.truncated || truncatedInput,
	}, nil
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
