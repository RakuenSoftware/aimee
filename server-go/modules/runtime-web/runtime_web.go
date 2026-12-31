// Package runtimeweb implements the runtime-web process's bounded RPC fault classification.
package runtimeweb

import (
	modulewire "github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/wire"
	"github.com/RakuenSoftware/aimee/server-go/modules/runtime-web/policy"
	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

const (
	EventClassify uint32 = 9985
	StageClassify uint32 = 1

	requestMagic   uint32 = 0x51455752
	responseMagic  uint32 = 0x53455752
	wireVersion    uint32 = 1
	kindMax               = 31
	requestKindOff        = 16
	requestLen            = 48
	responseLen           = 16
)

func decodeRequest(request []byte) (string, bool) {
	if len(request) != requestLen {
		return "", false
	}
	r := modulewire.NewReader(request, 0)
	if r.U32() != requestMagic || r.U32() != wireVersion {
		return "", false
	}
	wireLen := r.U32()
	if r.U32() != 0 {
		return "", false
	}
	return modulewire.DecodeFixedText(request[requestKindOff:], wireLen, kindMax)
}

// Handle maps one server-classified RPC fault kind onto runtime-web's HTTP status.
func Handle(invocation ring.ModuleInvocation, request []byte) ([]byte, ring.ModuleStatus) {
	kind, valid := decodeRequest(request)
	if invocation.StageID != StageClassify || !valid {
		return nil, ring.ModuleStatusInvalidRequest
	}
	if invocation.Cancelled() {
		return nil, ring.ModuleStatusCancelled
	}
	w := modulewire.NewWriter(responseLen)
	w.U32(responseMagic)
	w.U32(wireVersion)
	w.U32(uint32(policy.HTTPStatusForRPCFault(kind)))
	w.U32(0)
	return w.Buf, ring.ModuleStatusOK
}
