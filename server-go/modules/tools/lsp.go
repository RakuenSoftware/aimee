package tools

import (
	"bufio"
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os/exec"
	"strconv"
	"strings"
	"sync"
)

const (
	LSPSeverityError   = 1
	LSPSeverityWarning = 2
	LSPSeverityInfo    = 3
	LSPSeverityHint    = 4
)

type LSPDiagnostic struct {
	File     string `json:"file"`
	Line     int    `json:"line"`
	Col      int    `json:"col"`
	Severity int    `json:"severity"`
	Message  string `json:"message"`
}

type LSPLocation struct {
	File string `json:"file"`
	Line int    `json:"line"`
	Col  int    `json:"col"`
}

func LSPSeverityLabel(sev int) string {
	switch sev {
	case LSPSeverityError:
		return "error"
	case LSPSeverityWarning:
		return "warning"
	case LSPSeverityInfo:
		return "info"
	case LSPSeverityHint:
		return "hint"
	default:
		return "unknown"
	}
}

// LSPFrameWrite encodes a single JSON-RPC 2.0 Content-Length framed message.
func LSPFrameWrite(w io.Writer, payload []byte) error {
	header := fmt.Sprintf("Content-Length: %d\r\n\r\n", len(payload))
	if _, err := io.WriteString(w, header); err != nil {
		return err
	}
	_, err := w.Write(payload)
	return err
}

// LSPFrameRead decodes a single JSON-RPC 2.0 Content-Length framed message.
func LSPFrameRead(r *bufio.Reader, maxBytes int) ([]byte, error) {
	if maxBytes <= 0 {
		maxBytes = 4 << 20
	}
	contentLen := -1
	for {
		line, err := r.ReadString('\n')
		if err != nil {
			return nil, err
		}
		trimmed := strings.TrimRight(line, "\r\n")
		if trimmed == "" {
			break
		}
		if idx := strings.IndexByte(trimmed, ':'); idx > 0 {
			key := strings.ToLower(strings.TrimSpace(trimmed[:idx]))
			val := strings.TrimSpace(trimmed[idx+1:])
			if key == "content-length" {
				n, convErr := strconv.Atoi(val)
				if convErr != nil || n < 0 || n > maxBytes {
					return nil, fmt.Errorf("invalid Content-Length %q", val)
				}
				contentLen = n
			}
		}
	}
	if contentLen < 0 {
		return nil, errors.New("missing Content-Length header")
	}
	body := make([]byte, contentLen)
	if _, err := io.ReadFull(r, body); err != nil {
		return nil, err
	}
	return body, nil
}

// LSPParseDiagnostics parses an LSP textDocument/publishDiagnostics payload.
func LSPParseDiagnostics(rawJSON []byte, fallbackFile string, max int) ([]LSPDiagnostic, error) {
	if max <= 0 {
		max = 64
	}
	type rawDiag struct {
		Severity int    `json:"severity"`
		Message  string `json:"message"`
		Range    struct {
			Start struct {
				Line      int `json:"line"`
				Character int `json:"character"`
			} `json:"start"`
		} `json:"range"`
	}
	var msg struct {
		URI         string    `json:"uri"`
		Diagnostics []rawDiag `json:"diagnostics"`
		Params      struct {
			URI         string    `json:"uri"`
			Diagnostics []rawDiag `json:"diagnostics"`
		} `json:"params"`
	}
	if err := json.Unmarshal(rawJSON, &msg); err != nil {
		return nil, err
	}
	diags := msg.Params.Diagnostics
	uri := msg.Params.URI
	if len(diags) == 0 && len(msg.Diagnostics) > 0 {
		diags = msg.Diagnostics
		if uri == "" {
			uri = msg.URI
		}
	}
	file := strings.TrimPrefix(uri, "file://")
	if file == "" {
		file = fallbackFile
	}
	out := make([]LSPDiagnostic, 0, min(len(diags), max))
	for _, d := range diags {
		if len(out) >= max {
			break
		}
		sev := d.Severity
		if sev < LSPSeverityError || sev > LSPSeverityHint {
			sev = LSPSeverityError
		}
		out = append(out, LSPDiagnostic{
			File:     file,
			Line:     d.Range.Start.Line + 1,
			Col:      d.Range.Start.Character + 1,
			Severity: sev,
			Message:  strings.TrimSpace(d.Message),
		})
	}
	return out, nil
}

// LSPRenderContext renders bounded diagnostics, definitions, and references for
// agent tool context (matching lsp_render_context in src/modules/lsp/lsp_client.c).
func LSPRenderContext(focusFile string, diags []LSPDiagnostic, defs, refs []LSPLocation) string {
	var b strings.Builder
	if focusFile != "" {
		fmt.Fprintf(&b, "LSP context for %s:\n", focusFile)
	}
	if len(diags) > 0 {
		b.WriteString("Diagnostics:\n")
		for i, d := range diags {
			if i >= 12 {
				break
			}
			fmt.Fprintf(&b, "  %s:%d:%d [%s] %s\n", d.File, d.Line, d.Col, LSPSeverityLabel(d.Severity), d.Message)
		}
	}
	if len(defs) > 0 {
		b.WriteString("Definitions:\n")
		for i, loc := range defs {
			if i >= 12 {
				break
			}
			fmt.Fprintf(&b, "  %s:%d:%d\n", loc.File, loc.Line, loc.Col)
		}
	}
	if len(refs) > 0 {
		b.WriteString("References:\n")
		for i, loc := range refs {
			if i >= 12 {
				break
			}
			fmt.Fprintf(&b, "  %s:%d:%d\n", loc.File, loc.Line, loc.Col)
		}
	}
	return b.String()
}

// LSPManager manages stdio JSON-RPC 2.0 language server sessions in Go.
type LSPManager struct {
	mu      sync.Mutex
	servers map[string]*lspServerProc
	diags   map[string][]LSPDiagnostic
}

type lspServerProc struct {
	cmd    *exec.Cmd
	stdin  io.WriteCloser
	stdout *bufio.Reader
	nextID int
}

func NewLSPManager() *LSPManager {
	return &LSPManager{
		servers: make(map[string]*lspServerProc),
		diags:   make(map[string][]LSPDiagnostic),
	}
}

func (m *LSPManager) DiagSummary() (errs, warns, active int) {
	m.mu.Lock()
	defer m.mu.Unlock()
	active = len(m.servers)
	for _, list := range m.diags {
		for _, d := range list {
			switch d.Severity {
			case LSPSeverityError:
				errs++
			case LSPSeverityWarning:
				warns++
			}
		}
	}
	return errs, warns, active
}

func (m *LSPManager) RecordDiagnostics(file string, diags []LSPDiagnostic) {
	m.mu.Lock()
	m.diags[file] = append([]LSPDiagnostic(nil), diags...)
	m.mu.Unlock()
}

func (m *LSPManager) Diagnostics(file string) []LSPDiagnostic {
	m.mu.Lock()
	defer m.mu.Unlock()
	return append([]LSPDiagnostic(nil), m.diags[file]...)
}

// CallOneShot runs a bounded JSON-RPC request against a spawned stdio LSP binary
// (useful for stateless or isolated queries and tests).
func CallOneShot(ctx context.Context, binary string, args []string, requestJSON []byte) ([]byte, error) {
	cmd := exec.CommandContext(ctx, binary, args...)
	var inBuf bytes.Buffer
	if err := LSPFrameWrite(&inBuf, requestJSON); err != nil {
		return nil, err
	}
	cmd.Stdin = &inBuf
	out, err := cmd.Output()
	if err != nil {
		return nil, err
	}
	return LSPFrameRead(bufio.NewReader(bytes.NewReader(out)), 4<<20)
}
