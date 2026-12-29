package tools

import (
	"bytes"
	"encoding/json"
	"io"

	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

const (
	StageLSPBridge uint32 = 3
	EventLSPBridge uint32 = 6915 // 4096 + 11*256 + 3
)

type LSPBridgeRequest struct {
	Version int             `json:"version"`
	Op      string          `json:"op"` // "parse_diagnostics" | "render_context" | "diag_summary" | "record_diagnostics"
	File    string          `json:"file,omitempty"`
	RawJSON string          `json:"raw_json,omitempty"`
	Max     int             `json:"max,omitempty"`
	Diags   []LSPDiagnostic `json:"diags,omitempty"`
	Defs    []LSPLocation   `json:"defs,omitempty"`
	Refs    []LSPLocation   `json:"refs,omitempty"`
}

type LSPBridgeResponse struct {
	Diagnostics   []LSPDiagnostic `json:"diagnostics,omitempty"`
	Rendered      string          `json:"rendered,omitempty"`
	Errors        int             `json:"errors,omitempty"`
	Warnings      int             `json:"warnings,omitempty"`
	ActiveServers int             `json:"active_servers,omitempty"`
}

var defaultLSPManager = NewLSPManager()

func handleLSPBridge(invocation ring.ModuleInvocation, request []byte) ([]byte, ring.ModuleStatus) {
	if invocation.Cancelled() {
		return nil, ring.ModuleStatusCancelled
	}
	var req LSPBridgeRequest
	dec := json.NewDecoder(bytes.NewReader(request))
	dec.DisallowUnknownFields()
	if err := dec.Decode(&req); err != nil || dec.Decode(new(any)) != io.EOF || req.Version != 1 {
		return nil, ring.ModuleStatusInvalidRequest
	}
	var resp LSPBridgeResponse
	switch req.Op {
	case "parse_diagnostics":
		diags, err := LSPParseDiagnostics([]byte(req.RawJSON), req.File, req.Max)
		if err != nil {
			return nil, ring.ModuleStatusInvalidRequest
		}
		resp.Diagnostics = diags
	case "record_diagnostics":
		defaultLSPManager.RecordDiagnostics(req.File, req.Diags)
		resp.Errors, resp.Warnings, resp.ActiveServers = defaultLSPManager.DiagSummary()
	case "diag_summary":
		resp.Errors, resp.Warnings, resp.ActiveServers = defaultLSPManager.DiagSummary()
	case "render_context":
		resp.Rendered = LSPRenderContext(req.File, req.Diags, req.Defs, req.Refs)
	default:
		return nil, ring.ModuleStatusInvalidRequest
	}
	out, err := json.Marshal(resp)
	if err != nil {
		return nil, ring.ModuleStatusInternal
	}
	return out, ring.ModuleStatusOK
}
