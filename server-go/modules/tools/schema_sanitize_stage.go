package tools

import (
	"encoding/json"

	"github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/jsonx"
	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

const (
	StageSchemaSanitize uint32 = 5
	EventSchemaSanitize uint32 = 6917 // 4096 + 11*256 + 5
)

type SchemaSanitizeRequest struct {
	Version  int    `json:"version"`
	Provider string `json:"provider"`
	Schema   any    `json:"schema"`
}

type SchemaSanitizeResponse struct {
	Schema any `json:"schema"`
}

func handleSchemaSanitize(invocation ring.ModuleInvocation, request []byte) ([]byte, ring.ModuleStatus) {
	if invocation.Cancelled() {
		return nil, ring.ModuleStatusCancelled
	}
	var req SchemaSanitizeRequest
	if err := jsonx.DecodeStrict(request, &req); err != nil || req.Version != 1 || req.Schema == nil {
		return nil, ring.ModuleStatusInvalidRequest
	}
	sanitized := SanitizeToolSchema(req.Provider, req.Schema)
	out, err := json.Marshal(SchemaSanitizeResponse{Schema: sanitized})
	if err != nil {
		return nil, ring.ModuleStatusInternal
	}
	return out, ring.ModuleStatusOK
}
