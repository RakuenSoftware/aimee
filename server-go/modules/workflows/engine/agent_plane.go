package engine

import "github.com/RakuenSoftware/aimee/server-go/delegate"

// Delegate execution crosses the module bus through the repository-level
// delegate contract. These aliases keep the workflow engine API stable without
// making one Go module import another.
type (
	DelegateRequest       = delegate.DelegateRequest
	DelegateResult        = delegate.DelegateResult
	DelegateGroupResult   = delegate.DelegateGroupResult
	AgentClient           = delegate.AgentClient
	DelegateGroupClient   = delegate.DelegateGroupClient
	TerminationDiagnostic = delegate.TerminationDiagnostic
	// DelegateExecutionError carries the billing boundary across transport and
	// runner layers, so both sides must agree on the same type.
	DelegateExecutionError = delegate.DelegateExecutionError
)

var (
	ErrDelegateUnassignedExpired    = delegate.ErrDelegateUnassignedExpired
	ErrDelegateCancelUnacknowledged = delegate.ErrDelegateCancelUnacknowledged
	ErrDelegateTerminal             = delegate.ErrDelegateTerminal
	ErrDelegateOutputLimit          = delegate.ErrDelegateOutputLimit
	ErrDelegateCostLimitUnsupported = delegate.ErrDelegateCostLimitUnsupported
	ErrDelegateReplayUnavailable    = delegate.ErrDelegateReplayUnavailable
	ErrDelegateCapacityDeadline     = delegate.ErrDelegateCapacityDeadline
	ErrDelegateExecutionDeadline    = delegate.ErrDelegateExecutionDeadline
	ErrDelegateTurnCap              = delegate.ErrDelegateTurnCap

	safeDiagnostic         = delegate.SafeDiagnostic
	isCapacityBackpressure = delegate.IsCapacityBackpressure
)

const (
	terminationTurnCap           = delegate.TerminationTurnCap
	terminationExecutionDeadline = delegate.TerminationExecutionDeadline
	terminationCancelled         = delegate.TerminationCancelled
)
