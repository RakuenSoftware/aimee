package delegates

import (
	"github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/wire"
	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

const (
	StagePatchCoord uint32 = 9
	EventPatchCoord uint32 = 6665

	patchRequestMagic  uint32 = 0x51435044 /* "DPCQ" */
	patchResponseMagic uint32 = 0x53435044 /* "DPCS" */
	patchReqHeaderLen         = 16
	patchRespHeaderLen        = 4 + 18*4 + patchStateLen + patchNextCmdLen
	// task_id, step_id, handoff_valid, changed, passed, outside, overlap,
	// stale, actions -- then the three fixed strings.
	patchTaskRecordLen = 9*4 + patchStateLen*3 + patchNoteLen
)

func handlePatchCoord(invocation ring.ModuleInvocation, request []byte) ([]byte, ring.ModuleStatus) {
	if len(request) < patchReqHeaderLen || request[4] != wireVersion {
		return nil, ring.ModuleStatusInvalidRequest
	}
	c := wire.NewReader(request, 0)
	if c.U32() != patchRequestMagic {
		return nil, ring.ModuleStatusInvalidRequest
	}
	c.Skip(4)
	taskCount := c.Count(patchMaxTasks)
	c.Skip(4)
	if c.Bad() {
		return nil, ring.ModuleStatusInvalidRequest
	}

	tasks := make([]PatchTask, 0, taskCount)
	for i := 0; i < taskCount; i++ {
		id, stepID := int(c.I32()), int(c.I32())
		statusLen := int(c.U16())
		errorLen := int(c.U16())
		filesLen, resultLen := int(c.U32()), int(c.U32())
		task := PatchTask{
			ID:     id,
			StepID: stepID,
			Status: c.FixedStr(statusLen),
			Error:  c.FixedStr(errorLen),
			Files:  c.FixedStr(filesLen),
			Result: c.FixedStr(resultLen),
		}
		if c.Bad() {
			return nil, ring.ModuleStatusInvalidRequest
		}
		tasks = append(tasks, task)
	}
	if !c.Done() {
		return nil, ring.ModuleStatusInvalidRequest
	}
	if invocation.Cancelled() {
		return nil, ring.ModuleStatusCancelled
	}

	report := BuildPatchReport(tasks)

	w := wire.NewWriter(patchRespHeaderLen + len(report.Tasks)*patchTaskRecordLen)
	w.U32(patchResponseMagic)
	for _, v := range [...]int{
		len(report.Tasks), report.ImplementationPackets,
		report.Planned, report.Running, report.Returned, report.Verified,
		report.Reviewable, report.Accepted, report.Failed, report.NeedsSupervisor,
		report.InvalidHandoffs, report.OutsideOwnershipTouches, report.PatchOverlaps,
		report.StaleWorktrees, report.FocusedTestsPassed,
		report.ReviewerPackets, report.ReviewerBlockingFindings,
		report.ReviewerOwnerPacketRoutes,
	} {
		w.I32(int32(v))
	}
	w.FixedStr(report.ReviewerStatus, patchStateLen)
	w.FixedStr(report.RecommendedNextCommand, patchNextCmdLen)

	for _, tr := range report.Tasks {
		w.I32(int32(tr.TaskID))
		w.I32(int32(tr.StepID))
		w.BoolU32(tr.HandoffValid)
		w.I32(int32(tr.ChangedFilesCount))
		w.I32(int32(tr.PassedTests))
		w.I32(int32(tr.OutsideOwnershipCount))
		w.I32(int32(tr.OverlapTaskID))
		w.BoolU32(tr.StaleBase)
		w.I32(int32(tr.SupervisorActions))
		w.FixedStr(tr.TaskStatus, patchStateLen)
		w.FixedStr(tr.PatchState, patchStateLen)
		w.FixedStr(tr.HandoffStatus, patchStateLen)
		w.FixedStr(tr.Note, patchNoteLen)
	}
	return w.Buf, ring.ModuleStatusOK
}
