package delegates

import (
	"encoding/json"

	"github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/wire"
	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

// The wire for the launch decision.
//
// Unlike the delegate stages before it, this one carries prose -- titles,
// objectives, paths, and the briefs it returns -- so it is length-prefixed
// rather than fixed-width. Every read is bounds-checked against the remaining
// buffer and every count against a ceiling: a truncated or hostile request must
// be rejected, never partially believed, because a partially-read plan would
// launch a subset of the work and report success.

const (
	StageLaunchPlan uint32 = 19
	EventLaunchPlan uint32 = 6675

	launchPlanRequestMagic  uint32 = 0x514c5044 /* "DPLQ" */
	launchPlanResponseMagic uint32 = 0x494c5044 /* "DPLI": canonical launch message IR */

	// Ceilings. Generous against real plans, bounded against a malformed
	// length that would otherwise make us allocate on a whim.
	launchPlanMaxPackets    = 4096
	launchPlanMaxFiles      = 4096
	launchPlanMaxCandidates = 256
	launchPlanMaxStringLen  = 1 << 20
)

// handleLaunchPlan reads a plan and returns the steps, tasks, repairs and
// warnings it becomes -- or the reason it must not launch.
func handleLaunchPlan(invocation ring.ModuleInvocation, request []byte) ([]byte, ring.ModuleStatus) {
	r := wire.NewReader(request, 0)
	// Same header bytes as every other delegate stage: magic, then the version
	// in byte 4. The three bytes above it are reserved and must be zero, so a
	// future field cannot be introduced without this module noticing.
	if r.U32() != launchPlanRequestMagic || r.U32() != uint32(wireVersion) {
		return nil, ring.ModuleStatusInvalidRequest
	}

	maxConcurrent := int(int32(r.U32()))
	plan := LaunchPlan{Schema: r.Str(launchPlanMaxStringLen), Title: r.Str(launchPlanMaxStringLen)}
	plan.MissingOwnedFiles = r.Strings(launchPlanMaxFiles, launchPlanMaxStringLen)

	packetCount := r.Count(launchPlanMaxPackets)
	for i := 0; i < packetCount && !r.Bad(); i++ {
		p := LaunchPacket{
			ID:            r.Str(launchPlanMaxStringLen),
			Title:         r.Str(launchPlanMaxStringLen),
			Objective:     r.Str(launchPlanMaxStringLen),
			Role:          r.Str(launchPlanMaxStringLen),
			HandoffSchema: r.Str(launchPlanMaxStringLen),
		}
		fileCount := r.Count(launchPlanMaxFiles)
		for j := 0; j < fileCount && !r.Bad(); j++ {
			f := LaunchOwnedFile{Path: r.Str(launchPlanMaxStringLen)}
			f.Exists = r.U32() != 0
			f.Candidates = r.Strings(launchPlanMaxCandidates, launchPlanMaxStringLen)
			p.OwnedFiles = append(p.OwnedFiles, f)
		}
		plan.Packets = append(plan.Packets, p)
	}

	// A request with bytes left over is one this module read differently from
	// how the caller wrote it. Refuse rather than launch part of a plan.
	if !r.Done() {
		return nil, ring.ModuleStatusInvalidRequest
	}
	if invocation.Cancelled() {
		return nil, ring.ModuleStatusCancelled
	}

	d := PlanLaunch(plan, maxConcurrent)

	var w wire.Writer
	w.U32(launchPlanResponseMagic)
	w.Str(d.Error)
	w.U32(uint32(d.MaxConcurrent))

	w.U32(uint32(len(d.Steps)))
	for _, s := range d.Steps {
		w.Str(s.Action)
		w.Str(s.Precondition)
		w.Str(s.SuccessPredicate)
		w.Str(s.Rollback)
	}

	w.U32(uint32(len(d.Tasks)))
	for _, t := range d.Tasks {
		w.Strings(t.OwnedFiles)
		w.Str(t.Role)
		message, err := json.Marshal(t.Message)
		if err != nil {
			return nil, ring.ModuleStatusInternal
		}
		w.Str(string(message))
	}

	w.U32(uint32(len(d.Repairs)))
	for _, rep := range d.Repairs {
		w.Str(rep.From)
		w.Str(rep.To)
	}

	w.Strings(d.Warnings)
	return w.Buf, ring.ModuleStatusOK
}
