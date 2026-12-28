package responsecomposition

import (
	"encoding/json"

	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

const (
	EventCompletion uint32 = 7938
	StageCompletion uint32 = 2
)

func handleCompletion(invocation ring.ModuleInvocation, request []byte) ([]byte, ring.ModuleStatus) {
	if invocation.Cancelled() {
		return nil, ring.ModuleStatusCancelled
	}
	var decoded CompletionRequest
	if err := json.Unmarshal(request, &decoded); err != nil {
		return nil, ring.ModuleStatusInvalidRequest
	}
	resp, ok := EvaluateCompletion(decoded)
	if !ok {
		return nil, ring.ModuleStatusInvalidRequest
	}
	encoded, err := json.Marshal(resp)
	if err != nil {
		return nil, ring.ModuleStatusInternal
	}
	return encoded, ring.ModuleStatusOK
}
