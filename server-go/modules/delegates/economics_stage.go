package delegates

import (
	"github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/wire"
	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

const (
	StageEconomics uint32 = 8
	EventEconomics uint32 = 6664

	economicsRequestMagic  uint32 = 0x51434544 /* "DECQ" */
	economicsResponseMagic uint32 = 0x53434544 /* "DECS" */
	economicsReqHeaderLen         = 16
	economicsVerdictLen           = 32
	economicsAdviceLen            = 256
	economicsLabelLen             = 64
	// The two labels ride along so the verdict has exactly one rendering.
	// A caller formatting them itself would be a second copy that can
	// disagree with the verdict it is captioning.
	economicsResponseLen = 4 + 19*4 + economicsVerdictLen + economicsAdviceLen +
		2*economicsLabelLen
	economicsMaxTasks  = 4096
	economicsMaxAgents = 4096
)

// handleEconomics aggregates a coordinated run's cost to the supervisor.
//
// Tasks arrive as content: the four fields the rule reads, nothing else from
// the row. Agent tiers arrive the same way, because which seat is dear is the
// caller's configuration, not this module's state.
func handleEconomics(invocation ring.ModuleInvocation, request []byte) ([]byte, ring.ModuleStatus) {
	if len(request) < economicsReqHeaderLen || request[4] != wireVersion {
		return nil, ring.ModuleStatusInvalidRequest
	}
	c := wire.NewReader(request, 0)
	if c.U32() != economicsRequestMagic {
		return nil, ring.ModuleStatusInvalidRequest
	}
	c.Skip(4)
	taskCount := c.Count(economicsMaxTasks)
	agentCount := c.Count(economicsMaxAgents)
	if c.Bad() {
		return nil, ring.ModuleStatusInvalidRequest
	}

	tasks := make([]EconomicsTask, 0, taskCount)
	for i := 0; i < taskCount; i++ {
		statusLen, claimedLen := int(c.U16()), int(c.U16())
		filesLen, resultLen := int(c.U32()), int(c.U32())
		task := EconomicsTask{
			Status:    c.FixedStr(statusLen),
			ClaimedBy: c.FixedStr(claimedLen),
			Files:     c.FixedStr(filesLen),
			Result:    c.FixedStr(resultLen),
		}
		if c.Bad() {
			return nil, ring.ModuleStatusInvalidRequest
		}
		tasks = append(tasks, task)
	}
	agents := make([]AgentTier, 0, agentCount)
	for i := 0; i < agentCount; i++ {
		nameLen := int(c.U16())
		name := c.FixedStr(nameLen)
		tier := int(c.I32())
		if c.Bad() {
			return nil, ring.ModuleStatusInvalidRequest
		}
		agents = append(agents, AgentTier{Name: name, Tier: tier})
	}
	if !c.Done() {
		return nil, ring.ModuleStatusInvalidRequest
	}
	if invocation.Cancelled() {
		return nil, ring.ModuleStatusCancelled
	}

	report := BuildEconomicsReport(tasks, agents)

	w := wire.NewWriter(economicsResponseLen)
	w.U32(economicsResponseMagic)
	fields := []int{
		report.DelegateCount,
		report.TierCounts[0], report.TierCounts[1], report.TierCounts[2], report.TierCounts[3],
		report.UnknownTierCount,
		report.PromptTokensTotal, report.CompletionTokensTotal,
		report.DelegateTokensEstimated, report.TokenizedDelegateResults,
		report.SupervisorPromptTokensEstimated,
		report.HandoffCount, report.ValidHandoffs, report.InvalidHandoffs,
		report.FocusedTestsRunByDelegates, report.DelegatesWithFocusedTests,
		report.ManualIntegrationEvents, report.SupervisorActionsRequired,
		report.ReviewerFindingsBlocking,
	}
	for _, v := range fields {
		w.I32(int32(v))
	}
	w.FixedStr(report.Verdict, economicsVerdictLen)
	w.FixedStr(report.Recommendation, economicsAdviceLen)
	w.FixedStr(EconomicsVerdictText(report.Verdict), economicsLabelLen)
	w.FixedStr(EconomicsCostModelLabel(), economicsLabelLen)
	return w.Buf, ring.ModuleStatusOK
}
