package kb

import (
	"bytes"
	"encoding/json"
	"io"

	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

const (
	StageCSSAnalyze       uint32 = 2
	EventCSSAnalyze       uint32 = 4096 + PrincipalRef*256 + StageCSSAnalyze // 13058
	StageCSSRenderCompare uint32 = 3
	EventCSSRenderCompare uint32 = 4096 + PrincipalRef*256 + StageCSSRenderCompare // 13059
)

type CSSAnalyzeRequest struct {
	Version int    `json:"version"`
	Op      string `json:"op"` // "analyze" | "class_tokens"
	Text    string `json:"text"`
	Max     int    `json:"max,omitempty"`
}

type CSSAnalyzeResponse struct {
	Stylesheet  *CSSStylesheet `json:"stylesheet,omitempty"`
	ClassTokens []string       `json:"class_tokens,omitempty"`
}

type CSSRenderCompareRequest struct {
	Version    int    `json:"version"`
	BeforeJSON string `json:"before_json"`
	AfterJSON  string `json:"after_json"`
}

func handleCSSAnalyze(invocation ring.ModuleInvocation, frame []byte) ([]byte, ring.ModuleStatus) {
	if invocation.Cancelled() {
		return nil, ring.ModuleStatusCancelled
	}
	var req CSSAnalyzeRequest
	dec := json.NewDecoder(bytes.NewReader(frame))
	dec.DisallowUnknownFields()
	if err := dec.Decode(&req); err != nil || dec.Decode(new(any)) != io.EOF || req.Version != 1 {
		return nil, ring.ModuleStatusInvalidRequest
	}
	var resp CSSAnalyzeResponse
	switch req.Op {
	case "analyze":
		sheet := AnalyzeStylesheet(req.Text)
		resp.Stylesheet = &sheet
	case "class_tokens":
		resp.ClassTokens = ExtractClassTokens(req.Text, req.Max)
	default:
		return nil, ring.ModuleStatusInvalidRequest
	}
	out, err := json.Marshal(resp)
	if err != nil {
		return nil, ring.ModuleStatusInternal
	}
	return out, ring.ModuleStatusOK
}

func handleCSSRenderCompare(invocation ring.ModuleInvocation, frame []byte) ([]byte, ring.ModuleStatus) {
	if invocation.Cancelled() {
		return nil, ring.ModuleStatusCancelled
	}
	var req CSSRenderCompareRequest
	dec := json.NewDecoder(bytes.NewReader(frame))
	dec.DisallowUnknownFields()
	if err := dec.Decode(&req); err != nil || dec.Decode(new(any)) != io.EOF || req.Version != 1 {
		return nil, ring.ModuleStatusInvalidRequest
	}
	before, err := ParseRenderSnapshot(req.BeforeJSON)
	if err != nil {
		return nil, ring.ModuleStatusInvalidRequest
	}
	after, err := ParseRenderSnapshot(req.AfterJSON)
	if err != nil {
		return nil, ring.ModuleStatusInvalidRequest
	}
	res := CompareRenderSnapshots(before, after)
	out, err := json.Marshal(res)
	if err != nil {
		return nil, ring.ModuleStatusInternal
	}
	return out, ring.ModuleStatusOK
}
