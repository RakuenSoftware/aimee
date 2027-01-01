package benchmarks

import (
	modulewire "github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/wire"
	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

const (
	EventAblation uint32 = 10499
	StageAblation uint32 = 3

	ablationRequestMagic  uint32 = 0x51414242 // "BBAQ"
	ablationResponseMagic uint32 = 0x53414242 // "BBAS"
	ablationMaxNameLen           = 32
	ablationRequestLen           = 44
	ablationResponseLen          = 20

	AblationBitConfigured uint32 = 1 << 0
	AblationBitRescue     uint32 = 1 << 1
	AblationBitRespond    uint32 = 1 << 2
	AblationBitSampling   uint32 = 1 << 3
	AblationBitNormalize  uint32 = 1 << 4
	AblationBitRetry      uint32 = 1 << 5
)

const ablationAllBits = AblationBitConfigured | AblationBitRescue | AblationBitRespond |
	AblationBitSampling | AblationBitNormalize | AblationBitRetry

// ResolveAblationPreset resolves a benchmark ablation preset name into its
// deterministic feature bitmask, matching agent_eval_ablation_preset in C.
func ResolveAblationPreset(preset string) (uint32, bool) {
	if preset == "" || preset == "full" {
		return ablationAllBits, true
	}
	switch preset {
	case "no_rescue":
		return ablationAllBits &^ AblationBitRescue, true
	case "no_respond":
		return ablationAllBits &^ AblationBitRespond, true
	case "no_sampling":
		return ablationAllBits &^ AblationBitSampling, true
	case "no_normalize":
		return ablationAllBits &^ AblationBitNormalize, true
	case "no_retry":
		return ablationAllBits &^ AblationBitRetry, true
	case "bare":
		return AblationBitConfigured, true
	default:
		return 0, false
	}
}

func handleAblation(invocation ring.ModuleInvocation, request []byte) ([]byte, ring.ModuleStatus) {
	if len(request) != ablationRequestLen {
		return nil, ring.ModuleStatusInvalidRequest
	}
	r := modulewire.NewReader(request, 0)
	if r.U32() != ablationRequestMagic || r.U32() != wireVersion {
		return nil, ring.ModuleStatusInvalidRequest
	}
	nameLen := r.Count(ablationMaxNameLen)
	if r.Bad() || !modulewire.ZeroPadding(request[12+nameLen:]) {
		return nil, ring.ModuleStatusInvalidRequest
	}
	name := r.FixedStr(nameLen)
	if invocation.Cancelled() {
		return nil, ring.ModuleStatusCancelled
	}

	mask, ok := ResolveAblationPreset(name)
	w := modulewire.NewWriter(ablationResponseLen)
	w.U32(ablationResponseMagic)
	w.U32(wireVersion)
	if ok {
		w.U32(0)
		w.U32(mask)
	} else {
		w.U32(1)
		w.U32(0)
	}
	w.U32(0)
	return w.Buf, ring.ModuleStatusOK
}
