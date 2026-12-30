package delegates

import (
	"encoding/json"

	"github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/jsonx"
	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

const (
	StageExitClassify uint32 = 25
	EventExitClassify uint32 = 6681

	exitClassifyMaxRequest = 64 * 1024
)

func handleExitClassify(invocation ring.ModuleInvocation, request []byte) ([]byte, ring.ModuleStatus) {
	if invocation.Cancelled() {
		return nil, ring.ModuleStatusCancelled
	}
	if len(request) == 0 || len(request) > exitClassifyMaxRequest {
		return nil, ring.ModuleStatusInvalidRequest
	}
	var req ExitClassifyRequest
	if err := jsonx.DecodeStrict(request, &req); err != nil || req.Version != 1 {
		return nil, ring.ModuleStatusInvalidRequest
	}
	if req.Turns < 0 || req.ToolCalls < 0 || req.MaxTurnsLimit < 0 {
		return nil, ring.ModuleStatusInvalidRequest
	}
	if invocation.Cancelled() {
		return nil, ring.ModuleStatusCancelled
	}
	res := ClassifyExit(req)
	out, err := json.Marshal(res)
	if err != nil {
		return nil, ring.ModuleStatusInternal
	}
	return out, ring.ModuleStatusOK
}
