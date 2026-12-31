// Package workflows implements the workflows process's bounded advance decision.
package workflows

import (
	modulewire "github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/wire"
	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

const (
	EventAdvance uint32 = 9217
	StageAdvance uint32 = 1

	requestMagic  uint32 = 0x51414657
	responseMagic uint32 = 0x52414657
	wireVersion   uint32 = 1

	workItemMax  = 79
	workItemSlot = 80
	stageMax     = 63
	stageSlot    = 64
	stateMax     = 31
	stateSlot    = 32
	nonceMax     = 63
	nonceSlot    = 64

	requestBoundOff       = 44
	requestWorkItemOff    = 124
	requestObservedOff    = 204
	requestActualStageOff = 268
	requestActualStateOff = 332
	requestNonceOff       = 364
	requestLastNonceOff   = 428
	requestLen            = 492
	responseLen           = 16
)

// AdvanceOutcome is the workflow driver's decision for one requested transition.
type AdvanceOutcome uint32

const (
	AdvanceOK AdvanceOutcome = iota
	AdvanceReplay
	AdvanceStale
	AdvanceUnbound
	AdvanceTerminal
	AdvanceBadArgs
)

type advanceRequest struct {
	boundWorkItem string
	workItem      string
	observedStage string
	actualStage   string
	actualState   string
	nonce         string
	lastNonce     string
	haveNonce     bool
}

func decodeSlot(request []byte, offset, slotSize, length int) (string, bool) {
	if length < 0 || length >= slotSize {
		return "", false
	}
	return modulewire.DecodeFixedText(request[offset:offset+slotSize], uint32(length), uint32(slotSize-1))
}

func decodeRequest(request []byte) (advanceRequest, bool) {
	if len(request) != requestLen {
		return advanceRequest{}, false
	}
	r := modulewire.NewReader(request, 0)
	if r.U32() != requestMagic || r.U32() != wireVersion {
		return advanceRequest{}, false
	}
	haveNonceRaw := r.U32()
	if haveNonceRaw > 1 {
		return advanceRequest{}, false
	}
	lengths := [7]int{}
	maxima := [...]int{workItemMax, workItemMax, stageMax, stageMax, stateMax, nonceMax, nonceMax}
	for index := range lengths {
		lengths[index] = r.Count(maxima[index])
	}
	if r.U32() != 0 || r.Bad() {
		return advanceRequest{}, false
	}
	offsets := [...]int{requestBoundOff, requestWorkItemOff, requestObservedOff,
		requestActualStageOff, requestActualStateOff, requestNonceOff, requestLastNonceOff}
	slots := [...]int{workItemSlot, workItemSlot, stageSlot, stageSlot, stateSlot, nonceSlot, nonceSlot}
	values := [7]string{}
	for index := range values {
		var valid bool
		values[index], valid = decodeSlot(request, offsets[index], slots[index], lengths[index])
		if !valid {
			return advanceRequest{}, false
		}
	}
	haveNonce := haveNonceRaw == 1
	if haveNonce != (values[5] != "") {
		return advanceRequest{}, false
	}
	return advanceRequest{
		boundWorkItem: values[0],
		workItem:      values[1],
		observedStage: values[2],
		actualStage:   values[3],
		actualState:   values[4],
		nonce:         values[5],
		lastNonce:     values[6],
		haveNonce:     haveNonce,
	}, true
}

func decide(request advanceRequest) AdvanceOutcome {
	if request.workItem == "" || request.observedStage == "" {
		return AdvanceBadArgs
	}
	if request.boundWorkItem == "" || request.boundWorkItem != request.workItem {
		return AdvanceUnbound
	}
	if request.haveNonce && request.lastNonce != "" && request.nonce == request.lastNonce {
		return AdvanceReplay
	}
	switch request.actualState {
	case "accepted", "rejected", "abandoned":
		return AdvanceTerminal
	}
	if request.actualStage == "" || request.observedStage != request.actualStage {
		return AdvanceStale
	}
	return AdvanceOK
}

// Handle classifies an already-parsed advance request without performing the transition.
func Handle(invocation ring.ModuleInvocation, request []byte) ([]byte, ring.ModuleStatus) {
	decoded, valid := decodeRequest(request)
	if invocation.StageID != StageAdvance || !valid {
		return nil, ring.ModuleStatusInvalidRequest
	}
	if invocation.Cancelled() {
		return nil, ring.ModuleStatusCancelled
	}
	w := modulewire.NewWriter(responseLen)
	w.U32(responseMagic)
	w.U32(wireVersion)
	w.U32(uint32(decide(decoded)))
	w.U32(0)
	return w.Buf, ring.ModuleStatusOK
}
