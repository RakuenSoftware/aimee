package tools

import (
	"encoding/json"

	"github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/jsonx"
	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

const (
	StageArgsCanonicalize uint32 = 6
	EventArgsCanonicalize uint32 = 6918 // 4096 + 11*256 + 6
)

type ArgsCanonicalizeRequest struct {
	Version int            `json:"version"`
	Schema  map[string]any `json:"schema,omitempty"`
	Args    any            `json:"args"`
}

type ArgsCanonicalizeResponse struct {
	Args any `json:"args"`
}

func handleArgsCanonicalize(invocation ring.ModuleInvocation, request []byte) ([]byte, ring.ModuleStatus) {
	if invocation.Cancelled() {
		return nil, ring.ModuleStatusCancelled
	}
	var req ArgsCanonicalizeRequest
	if err := jsonx.DecodeStrict(request, &req); err != nil || req.Version != 1 || req.Args == nil {
		return nil, ring.ModuleStatusInvalidRequest
	}
	canonical := CanonicalizeToolArgs(req.Schema, req.Args)
	out, err := json.Marshal(ArgsCanonicalizeResponse{Args: canonical})
	if err != nil {
		return nil, ring.ModuleStatusInternal
	}
	return out, ring.ModuleStatusOK
}
