// Package roundtable implements the roundtable process wire contract.
package roundtable

import (
	modulewire "github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/wire"
	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

const (
	EventDeliberate uint32 = 9473
	StageDeliberate uint32 = 1

	requestMagic        uint32 = 0x52475452
	responseMagic       uint32 = 0x44475452
	wireVersion         uint32 = 1
	severityMax                = 15
	requestLen                 = 40
	responseLen                = 32
	requestSeverityOff         = 24
	responseSeverityOff        = 16
)

const (
	ReplayMatch uint32 = iota
	ReplayCorrected
	ReplayContradicted
	ReplayNoEvidence
	ReplayVacuous
	ReplayIndexUnavailable
)

const (
	VerifyKeep uint32 = iota
	VerifyCap
	VerifyDegrade
	VerifyReject
)

func normalizedSeverity(claimed string) string {
	if claimed == "" {
		return "suggestion"
	}
	return claimed
}

func cappedSeverity(claimed string) string {
	if claimed == "blocking" {
		return "suggestion"
	}
	return normalizedSeverity(claimed)
}

// Handle serves the stages that need nothing but their arguments, so they are
// available whether or not this process can reach the delegate plane: the
// deliberation rubric and chunk planning. Review is added on top by NewHandler
// only when a reviewer exists.
func Handle(invocation ring.ModuleInvocation, request []byte) ([]byte, ring.ModuleStatus) {
	if invocation.StageID == StageChunkPlan {
		return handleChunkPlan(invocation, request)
	}
	if invocation.StageID == StagePipelineEval {
		return handlePipelineEval(invocation, request)
	}
	if invocation.StageID == StagePresetValidate {
		return handlePresetValidate(invocation, request)
	}
	if invocation.StageID == StageCaptureParse {
		return handleCaptureParse(invocation, request)
	}
	if invocation.StageID != StageDeliberate || len(request) != requestLen {
		return nil, ring.ModuleStatusInvalidRequest
	}
	r := modulewire.NewReader(request, 0)
	if r.U32() != requestMagic || r.U32() != wireVersion {
		return nil, ring.ModuleStatusInvalidRequest
	}
	status := r.U32()
	factualWord := r.U32()
	severityLen := r.Count(severityMax)
	if r.Bad() || status > ReplayIndexUnavailable || factualWord > 1 || r.U32() != 0 ||
		!modulewire.ZeroPadding(request[requestSeverityOff+severityLen:]) {
		return nil, ring.ModuleStatusInvalidRequest
	}
	if invocation.Cancelled() {
		return nil, ring.ModuleStatusCancelled
	}

	factual := factualWord == 1
	claimed := r.FixedStr(severityLen)
	action := uint32(VerifyCap)
	severity := ""
	switch status {
	case ReplayContradicted, ReplayVacuous:
		action = VerifyReject
	case ReplayIndexUnavailable:
		action = VerifyDegrade
		severity = normalizedSeverity(claimed)
	case ReplayNoEvidence:
		severity = cappedSeverity(claimed)
	case ReplayMatch, ReplayCorrected:
		if factual {
			action = VerifyKeep
			severity = normalizedSeverity(claimed)
		} else {
			severity = cappedSeverity(claimed)
		}
	}

	w := modulewire.NewWriter(responseLen)
	w.U32(responseMagic)
	w.U32(action)
	w.U32(uint32(len(severity)))
	w.U32(0)
	w.FixedStr(severity, responseLen-responseSeverityOff)
	return w.Buf, ring.ModuleStatusOK
}
