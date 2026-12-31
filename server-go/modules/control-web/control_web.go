// Package controlweb implements the control-web process's bounded proxy-route authorization.
package controlweb

import (
	"github.com/RakuenSoftware/aimee/server-go/modules/control-web/policy"
	modulewire "github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/wire"
	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

const (
	EventAuthorize uint32 = 10241
	StageAuthorize uint32 = 1

	requestMagic  uint32 = 0x51455743
	responseMagic uint32 = 0x53455743
	wireVersion   uint32 = 1

	TargetConsoleAdmin uint32 = 1
	TargetFleet        uint32 = 2

	methodMax        = 15
	pathMax          = 511
	requestMethodOff = 32
	requestPathOff   = 48
	requestLen       = 560
	responseLen      = 16
)

func decodeRequest(request []byte) (uint32, string, string, bool) {
	if len(request) != requestLen {
		return 0, "", "", false
	}
	r := modulewire.NewReader(request, 0)
	if r.U32() != requestMagic || r.U32() != wireVersion {
		return 0, "", "", false
	}
	target := r.U32()
	methodLen := r.U32()
	pathLen := r.U32()
	if r.U32() != 0 || r.U32() != 0 || r.U32() != 0 ||
		(target != TargetConsoleAdmin && target != TargetFleet) {
		return 0, "", "", false
	}
	method, valid := modulewire.DecodeFixedText(request[requestMethodOff:requestPathOff], methodLen, methodMax)
	if !valid {
		return 0, "", "", false
	}
	path, valid := modulewire.DecodeFixedText(request[requestPathOff:], pathLen, pathMax)
	if !valid {
		return 0, "", "", false
	}
	return target, method, path, true
}

// Handle authorizes one control-web proxy route with the same policy used by
// the physical HTTPS/session provider.
func Handle(invocation ring.ModuleInvocation, request []byte) ([]byte, ring.ModuleStatus) {
	target, method, path, valid := decodeRequest(request)
	if invocation.StageID != StageAuthorize || !valid {
		return nil, ring.ModuleStatusInvalidRequest
	}
	if invocation.Cancelled() {
		return nil, ring.ModuleStatusCancelled
	}
	allowed := policy.ConsoleAdminAllows(method, path)
	if target == TargetFleet {
		allowed = policy.FleetAllows(method, path)
	}
	w := modulewire.NewWriter(responseLen)
	w.U32(responseMagic)
	w.U32(wireVersion)
	w.BoolU32(allowed)
	w.U32(0)
	return w.Buf, ring.ModuleStatusOK
}
