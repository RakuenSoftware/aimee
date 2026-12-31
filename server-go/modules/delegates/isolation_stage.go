package delegates

import (
	"encoding/binary"

	"github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/wire"
	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

// Judging whether a container the runtime just started is actually isolated.
//
// The caller runs the probe -- that is I/O, and inspecting a container is its
// job. What the report MEANS, and what to do about it, is decided here: reading
// the probe and judging it are one rule, because the whole difficulty is that
// "the probe failed" and "the sandbox is open" look the same from here.

const (
	StageIsolation uint32 = 14
	EventIsolation uint32 = 6670

	isolationRequestMagic  uint32 = 0x51534944 /* "DISQ" */
	isolationResponseMagic uint32 = 0x53534944 /* "DISS" */
	isolationReqHeaderLen         = 16

	isolationFlagProbeFailed uint8 = 1

	isolationReportMax = 1 << 16
)

// handleIsolation reads the probe report and returns the verdict.
//
// The report arrives as content: the module never runs a container runtime.
func handleIsolation(invocation ring.ModuleInvocation, request []byte) ([]byte, ring.ModuleStatus) {
	if len(request) < isolationReqHeaderLen ||
		binary.LittleEndian.Uint32(request[0:4]) != isolationRequestMagic ||
		request[4] != wireVersion || request[5] > 3 {
		return nil, ring.ModuleStatusInvalidRequest
	}
	probeFailed := request[5]&isolationFlagProbeFailed != 0

	reportLen := int(binary.LittleEndian.Uint32(request[8:12]))
	if reportLen > isolationReportMax {
		return nil, ring.ModuleStatusInvalidRequest
	}
	c := wire.NewReader(request, isolationReqHeaderLen)
	report := c.FixedStr(reportLen)
	if !c.Done() {
		return nil, ring.ModuleStatusInvalidRequest
	}
	if invocation.Cancelled() {
		return nil, ring.ModuleStatusCancelled
	}

	verdict := JudgeIsolation(ParseIsolationProbe(report, probeFailed))

	// The reason travels with the verdict. A caller that logged its own wording
	// would describe a judgement it did not make, and the wording is the part an
	// operator acts on.
	response := make([]byte, 16, 16+len(verdict.Reason))
	binary.LittleEndian.PutUint32(response[0:4], isolationResponseMagic)
	putBool(response[4:8], verdict.Refuse)
	putBool(response[8:12], false)
	putBool(response[12:16], verdict.Refuse)
	response = append(response, verdict.Reason...)
	return response, ring.ModuleStatusOK
}
