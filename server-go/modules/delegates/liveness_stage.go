package delegates

import (
	"github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/wire"
	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

const (
	StageLiveness uint32 = 24
	EventLiveness uint32 = 6680

	livenessRequestMagic  uint32 = 0x51564c44 /* "DLVQ" */
	livenessResponseMagic uint32 = 0x53564c44 /* "DLVS" */
	livenessHeaderLen            = 8
	livenessResponseLen          = 8

	LivenessFlagEmpty          uint32 = 1 << 0
	LivenessFlagDegenerate     uint32 = 1 << 1
	LivenessFlagUnexecutedPlan uint32 = 1 << 2
	LivenessFlagPrematureStop  uint32 = 1 << 3
)

func handleLiveness(invocation ring.ModuleInvocation, request []byte) ([]byte, ring.ModuleStatus) {
	if len(request) < livenessHeaderLen ||
		request[4] != wireVersion || request[5] != 0 || request[6] != 0 || request[7] != 0 {
		return nil, ring.ModuleStatusInvalidRequest
	}
	r := wire.NewReader(request, 0)
	if r.U32() != livenessRequestMagic {
		return nil, ring.ModuleStatusInvalidRequest
	}
	if invocation.Cancelled() {
		return nil, ring.ModuleStatusCancelled
	}

	v := ClassifyLiveness(string(request[livenessHeaderLen:]))
	var flags uint32
	if v.Empty {
		flags |= LivenessFlagEmpty
	}
	if v.Degenerate {
		flags |= LivenessFlagDegenerate
	}
	if v.UnexecutedPlan {
		flags |= LivenessFlagUnexecutedPlan
	}
	if v.PrematureStop {
		flags |= LivenessFlagPrematureStop
	}

	w := wire.NewWriter(livenessResponseLen)
	w.U32(livenessResponseMagic)
	w.U32(flags)
	return w.Buf, ring.ModuleStatusOK
}
