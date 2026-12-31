package delegates

import (
	"github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/wire"
	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

// Did the delegate touch the files its brief named?
//
// Length-prefixed like the launch-plan stage, and for the same reason: this
// carries prose and a variable number of paths. Every read is bounds-checked and
// every count capped; a request read differently from how it was written would
// produce a verdict about a different set of files than the caller asked about.

const (
	StageNamedFileDrift uint32 = 21
	EventNamedFileDrift uint32 = 6677

	driftRequestMagic  uint32 = 0x51465244 /* "DRFQ" */
	driftResponseMagic uint32 = 0x53465244 /* "DRFS" */

	driftMaxPaths                 = 256
	driftMaxIndexHits             = 64
	driftFlagWritesAllowed uint32 = 1 << 0
	driftFlagPathExist     uint32 = 1 << 0
	driftFlagPathDiff      uint32 = 1 << 1
)

func handleNamedFileDrift(invocation ring.ModuleInvocation, request []byte) ([]byte, ring.ModuleStatus) {
	r := wire.NewReader(request, 0)
	if r.U32() != driftRequestMagic || r.U32() != uint32(wireVersion) {
		return nil, ring.ModuleStatusInvalidRequest
	}

	flags := r.U32()
	if flags&^driftFlagWritesAllowed != 0 {
		return nil, ring.ModuleStatusInvalidRequest
	}

	facts := DriftFacts{
		Prompt:        r.Str(launchPlanMaxStringLen),
		Response:      r.Str(launchPlanMaxStringLen),
		WorktreePath:  r.Str(launchPlanMaxStringLen),
		WritesAllowed: flags&driftFlagWritesAllowed != 0,
	}

	count := r.Count(driftMaxPaths)
	for i := 0; i < count && !r.Bad(); i++ {
		p := NamedPath{Path: r.Str(launchPlanMaxStringLen)}
		pathFlags := r.U32()
		if pathFlags&^(driftFlagPathExist|driftFlagPathDiff) != 0 {
			return nil, ring.ModuleStatusInvalidRequest
		}
		p.Exists = pathFlags&driftFlagPathExist != 0
		p.InDiff = pathFlags&driftFlagPathDiff != 0
		p.IndexHitFiles = r.Strings(driftMaxIndexHits, launchPlanMaxStringLen)
		facts.Paths = append(facts.Paths, p)
	}

	if !r.Done() {
		return nil, ring.ModuleStatusInvalidRequest
	}
	if invocation.Cancelled() {
		return nil, ring.ModuleStatusCancelled
	}

	v := JudgeNamedFileDrift(facts)

	var w wire.Writer
	w.U32(driftResponseMagic)
	w.U32(uint32(v.Severity))
	w.Str(v.Message)
	return w.Buf, ring.ModuleStatusOK
}
