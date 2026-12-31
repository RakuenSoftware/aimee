// Package routing implements the route-selection process wire contract.
package routing

import (
	"sync/atomic"

	"github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/wire"
	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

const (
	EventKind        uint32 = 6401
	StageSelect      uint32 = 1
	requestMagic     uint32 = 0x54554f52
	responseMagic    uint32 = 0x4c455352
	wireVersion      uint16 = 1
	requestLen              = 12
	responseLen             = 8
	selectBalanced   uint16 = 1
	selectRandomized uint16 = 2
)

// Selector owns the round-robin cursor for one routing process.
type Selector struct {
	cursor atomic.Uint32
}

var defaultSelector Selector

func mix64(value uint64) uint64 {
	value ^= value >> 30
	value *= 0xbf58476d1ce4e5b9
	value ^= value >> 27
	value *= 0x94d049bb133111eb
	return value ^ (value >> 31)
}

// Handle mirrors the C routing adapter exactly.
func Handle(invocation ring.ModuleInvocation, request []byte) ([]byte, ring.ModuleStatus) {
	return defaultSelector.Handle(invocation, request)
}

// Handle selects a candidate using this selector's independent cursor.
func (s *Selector) Handle(invocation ring.ModuleInvocation, request []byte) ([]byte, ring.ModuleStatus) {
	if invocation.StageID == StagePlan {
		return handlePlan(invocation, request)
	}
	if invocation.StageID != StageSelect {
		return nil, ring.ModuleStatusInvalidRequest
	}
	// The C adapter observes cancellation before decoding the route body. Preserve
	// that precedence so a cancelled malformed request has the same result.
	if invocation.Cancelled() {
		return nil, ring.ModuleStatusCancelled
	}
	if len(request) != requestLen {
		return nil, ring.ModuleStatusInvalidRequest
	}
	r := wire.NewReader(request, 0)
	if r.U32() != requestMagic || r.U16() != wireVersion {
		return nil, ring.ModuleStatusInvalidRequest
	}
	mode := r.U16()
	candidateCount := r.U32()
	if candidateCount == 0 || (mode != selectBalanced && mode != selectRandomized) {
		return nil, ring.ModuleStatusInvalidRequest
	}
	var selected uint32
	if mode == selectBalanced {
		selected = (s.cursor.Add(1) - 1) % candidateCount
	} else {
		selected = uint32(mix64(invocation.TraceID) % uint64(candidateCount))
	}
	if invocation.Cancelled() {
		return nil, ring.ModuleStatusCancelled
	}
	w := wire.NewWriter(responseLen)
	w.U32(responseMagic)
	w.U32(selected)
	return w.Buf, ring.ModuleStatusOK
}
