// Package responsecomposition implements the response-composition process wire contract.
package responsecomposition

import (
	"bytes"
	"fmt"

	"github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/wire"
	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

const (
	EventKind        uint32 = 7937
	StageCompose     uint32 = 1
	requestMagic     uint32 = 0x59454b52
	responseMagic    uint32 = 0x504d4f43
	wireVersion      byte   = 1
	fieldCount              = 9
	requestHeaderLen        = 12
	keyMax                  = 255
	fnvBasis         uint64 = 1469598103934665603
	fnvSecondBasis   uint64 = 0x84222325cbf29ce4
	fnvPrime         uint64 = 1099511628211
	fnvSecondSeed    uint64 = 0x9e3779b97f4a7c15
)

func fnv1a(value []byte) uint64 {
	hash := uint64(fnvBasis)
	for _, item := range value {
		hash ^= uint64(item)
		hash *= fnvPrime
	}
	return hash
}

func fnvField(hash uint64, seed uint64, value []byte) uint64 {
	hash ^= seed
	for _, item := range value {
		hash ^= uint64(item)
		hash *= fnvPrime
	}
	hash ^= 0x1e
	return hash * fnvPrime
}

func decodeRequest(request []byte) ([fieldCount][]byte, bool, bool) {
	var fields [fieldCount][]byte
	if len(request) < requestHeaderLen ||
		request[4] != wireVersion || request[5] != 0 || request[6] != fieldCount ||
		request[7] != 0 {
		return fields, false, false
	}
	r := wire.NewReader(request, 0)
	if r.U32() != requestMagic {
		return fields, false, false
	}
	r.Skip(4)
	streamValue := r.U32()
	if streamValue > 1 {
		return fields, false, false
	}
	for index := range fields {
		length := r.U32()
		if r.Bad() || uint64(length) > uint64(r.Remaining()) {
			return fields, false, false
		}
		fields[index] = []byte(r.FixedStr(int(length)))
	}
	if !r.Done() || len(fields[0]) > 128 {
		return fields, false, false
	}
	return fields, streamValue != 0, true
}

// Handle creates the deterministic response deduplication key or evaluates the
// canonical gateway completion gate.
func Handle(invocation ring.ModuleInvocation, request []byte) ([]byte, ring.ModuleStatus) {
	if invocation.StageID == StageCompletion {
		return handleCompletion(invocation, request)
	}
	if invocation.StageID != StageCompose {
		return nil, ring.ModuleStatusInvalidRequest
	}
	fields, stream, ok := decodeRequest(request)
	if !ok {
		return nil, ring.ModuleStatusInvalidRequest
	}
	if invocation.Cancelled() {
		return nil, ring.ModuleStatusCancelled
	}

	hashes := fmt.Sprintf("%016x%016x%016x", fnv1a(fields[6]), fnv1a(fields[7]), fnv1a(fields[8]))
	first, second := uint64(fnvBasis), uint64(fnvSecondBasis)
	for index := 1; index <= 4; index++ {
		first = fnvField(first, 0, fields[index])
		second = fnvField(second, fnvSecondSeed, fields[index])
	}
	streamByte := byte('0')
	if stream {
		streamByte = '1'
	}
	first = fnvField(first, 0, []byte{streamByte})
	second = fnvField(second, fnvSecondSeed, []byte{streamByte})
	first = fnvField(first, 0, fields[5])
	second = fnvField(second, fnvSecondSeed, fields[5])
	first = fnvField(first, 0, []byte(hashes))
	second = fnvField(second, fnvSecondSeed, []byte(hashes))

	principal := fields[0]
	if terminator := bytes.IndexByte(principal, 0); terminator >= 0 {
		principal = principal[:terminator]
	}
	if len(principal) == 0 {
		principal = []byte("anon")
	}
	key := fmt.Sprintf("%s|%016x%016x", principal, first, second)
	if len(key) > keyMax {
		return nil, ring.ModuleStatusInternal
	}
	w := wire.NewWriter(4 + len(key))
	w.U32(responseMagic)
	w.Buf = append(w.Buf, key...)
	return w.Buf, ring.ModuleStatusOK
}
