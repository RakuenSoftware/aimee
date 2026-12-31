package tools

import (
	"bytes"
	"encoding/json"

	"github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/jsonx"
	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

const (
	StageArgsCanonicalize uint32 = 6
	EventArgsCanonicalize uint32 = 6918 // 4096 + 11*256 + 6
)

type ArgsCanonicalizeRequest struct {
	Version int             `json:"version"`
	Schema  map[string]any  `json:"schema,omitempty"`
	Args    json.RawMessage `json:"args"`
}

type ArgsCanonicalizeResponse struct {
	Args any `json:"args"`
}

func marshalNoEscapeHTML(v any) ([]byte, error) {
	var buf bytes.Buffer
	enc := json.NewEncoder(&buf)
	enc.SetEscapeHTML(false)
	if err := enc.Encode(v); err != nil {
		return nil, err
	}
	return bytes.TrimSuffix(buf.Bytes(), []byte("\n")), nil
}

func handleArgsCanonicalize(invocation ring.ModuleInvocation, request []byte) ([]byte, ring.ModuleStatus) {
	if invocation.Cancelled() {
		return nil, ring.ModuleStatusCancelled
	}
	var req ArgsCanonicalizeRequest
	if err := jsonx.DecodeStrict(request, &req); err != nil || req.Version != 1 {
		return nil, ring.ModuleStatusInvalidRequest
	}
	trimmedArgs := bytes.TrimSpace(req.Args)
	if len(trimmedArgs) == 0 || bytes.Equal(trimmedArgs, []byte("null")) {
		return nil, ring.ModuleStatusInvalidRequest
	}
	var parsed any
	if err := json.Unmarshal(trimmedArgs, &parsed); err != nil || parsed == nil {
		return nil, ring.ModuleStatusInvalidRequest
	}
	canonical, changed := canonicalizeToolArgsTracked(req.Schema, parsed)
	// Preserve exact key order and formatting when no alias or coercion changed
	// any field, matching C cJSON_Duplicate so strict canonical equality checks
	// (dispatch_tool_call_ir_ctx_status) see identical bytes for already-canonical args.
	var replyArgs any = canonical
	if !changed {
		replyArgs = json.RawMessage(trimmedArgs)
	}
	out, err := marshalNoEscapeHTML(ArgsCanonicalizeResponse{Args: replyArgs})
	if err != nil {
		return nil, ring.ModuleStatusInternal
	}
	return out, ring.ModuleStatusOK
}
