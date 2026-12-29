package kb

import (
	"bytes"
	"encoding/json"
	"io"

	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

const (
	StageCodeExtract uint32 = 4
	EventCodeExtract uint32 = 4096 + PrincipalRef*256 + StageCodeExtract // 13060
)

type CodeExtractRequest struct {
	Version    int    `json:"version"`
	Op         string `json:"op"` // "extract" | "match_line" | "outline"
	Ext        string `json:"ext"`
	Content    string `json:"content"`
	Snippet    string `json:"snippet,omitempty"`
	SnapshotID string `json:"snapshot_id,omitempty"`
	MaxItems   int    `json:"max_items,omitempty"`
}

type CodeExtractResponse struct {
	Extract *CodeExtractResult `json:"extract,omitempty"`
	Line    int                `json:"line,omitempty"`
	Outline string             `json:"outline,omitempty"`
}

func handleCodeExtract(invocation ring.ModuleInvocation, frame []byte) ([]byte, ring.ModuleStatus) {
	if invocation.Cancelled() {
		return nil, ring.ModuleStatusCancelled
	}
	var req CodeExtractRequest
	dec := json.NewDecoder(bytes.NewReader(frame))
	dec.DisallowUnknownFields()
	if err := dec.Decode(&req); err != nil || dec.Decode(new(any)) != io.EOF || req.Version != 1 {
		return nil, ring.ModuleStatusInvalidRequest
	}
	var resp CodeExtractResponse
	switch req.Op {
	case "extract":
		r := ExtractCode(req.Ext, req.Content, req.MaxItems)
		resp.Extract = &r
	case "match_line":
		resp.Line = MatchLine(req.Content, req.Snippet)
	case "outline":
		resp.Outline = FormatOutline(req.Content, req.Ext, req.SnapshotID)
	default:
		return nil, ring.ModuleStatusInvalidRequest
	}
	out, err := json.Marshal(resp)
	if err != nil {
		return nil, ring.ModuleStatusInternal
	}
	return out, ring.ModuleStatusOK
}
