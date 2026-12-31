package delegates

import (
	"github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/wire"
	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

// Asking the module what a delegate needs from the workspace.
//
// This is the first of the two calls that run a delegate: the caller asks what
// to request, puts that to the workspace module, and comes back with the answer
// to have the container specified. Splitting it here is not ceremony -- the
// worktree must exist before there is a path to mount, so the decision and the
// creation cannot be one round trip.
//
// A refusal is a refusal. When the delegate id cannot name a branch this
// returns invalid-request rather than a plan with the name left out, because a
// write delegate with no worktree of its own would silently edit its parent's.

const (
	StageWorktreePlan uint32 = 11
	EventWorktreePlan uint32 = 6667

	worktreePlanRequestMagic  uint32 = 0x51545744 /* "DWTQ" */
	worktreePlanResponseMagic uint32 = 0x53545744 /* "DWTS" */
	worktreePlanReqHeaderLen         = 16
	// isolated, read-only, then the work name. The name is bounded, so a fixed
	// field is enough and the response has no length arithmetic to get wrong.
	// The field is workNameMax plus room for the terminator: sized exactly, a
	// full-length name would be truncated into a DIFFERENT branch name than the
	// one decided above, and silently.
	worktreePlanWorkNameLen   = workNameMax + 4
	worktreePlanResponseLen   = 4 + 4 + 4 + worktreePlanWorkNameLen
	worktreePlanDelegateIDMax = 128
)

// handleWorktreePlan answers what to ask the workspace module for.
//
// Whether this delegate writes, and which delegate it is, arrive as content.
// The module looks neither up: both are the caller's facts, and a module that
// remembered them would be tracking someone else's state.
func handleWorktreePlan(invocation ring.ModuleInvocation, request []byte) ([]byte, ring.ModuleStatus) {
	if len(request) < worktreePlanReqHeaderLen || request[4] != wireVersion {
		return nil, ring.ModuleStatusInvalidRequest
	}
	// The caller's COMPOSED answer, not the role. A write role whose prompt does
	// not ask for writes needs no worktree of its own.
	if request[5] > 1 {
		return nil, ring.ModuleStatusInvalidRequest
	}
	writesAllowed := request[5] == 1

	c := wire.NewReader(request, 0)
	if c.U32() != worktreePlanRequestMagic {
		return nil, ring.ModuleStatusInvalidRequest
	}
	c.Skip(4)
	// The length lives in the fixed header; the body starts after it.
	idLen := c.Count(worktreePlanDelegateIDMax)
	c.Skip(4)
	delegateID := c.FixedStr(idLen)
	if !c.Done() {
		return nil, ring.ModuleStatusInvalidRequest
	}
	if invocation.Cancelled() {
		return nil, ring.ModuleStatusCancelled
	}

	plan, err := PlanWorktree(writesAllowed, delegateID)
	if err != nil {
		return nil, ring.ModuleStatusInvalidRequest
	}

	w := wire.NewWriter(worktreePlanResponseLen)
	w.U32(worktreePlanResponseMagic)
	w.BoolU32(plan.Isolated)
	w.BoolU32(plan.ReadOnlyMount)
	w.FixedStr(plan.WorkName, worktreePlanWorkNameLen)
	return w.Buf, ring.ModuleStatusOK
}
