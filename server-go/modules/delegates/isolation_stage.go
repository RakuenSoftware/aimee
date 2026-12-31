package delegates

import (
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
	if len(request) < isolationReqHeaderLen || request[4] != wireVersion || request[5] > 3 {
		return nil, ring.ModuleStatusInvalidRequest
	}
	probeFailed := request[5]&isolationFlagProbeFailed != 0

	c := wire.NewReader(request, 0)
	if c.U32() != isolationRequestMagic {
		return nil, ring.ModuleStatusInvalidRequest
	}
	c.Skip(4)
	reportLen := c.Count(isolationReportMax)
	c.Skip(4)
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
	w := wire.NewWriter(16 + len(verdict.Reason))
	w.U32(isolationResponseMagic)
	w.BoolU32(verdict.Refuse)
	w.BoolU32(false)
	w.BoolU32(verdict.Refuse)
	w.Buf = append(w.Buf, verdict.Reason...)
	return w.Buf, ring.ModuleStatusOK
}
