package reverseengineering

import "encoding/json"

// RetryClass declares whether a caller may safely retry a failed operation.
type RetryClass string

const (
	Retryable   RetryClass = "retryable"
	ChangeFirst RetryClass = "change_first"
	NeverRetry  RetryClass = "never"
)

// ErrorCategory classifies failures by owning boundary so callers never mistake
// a valid lookup miss or target defect for a schema violation.
type ErrorCategory string

const (
	CategoryInvalidRequest          ErrorCategory = "invalid_request"
	CategoryLookupMiss              ErrorCategory = "lookup_miss"
	CategoryTargetMalformed         ErrorCategory = "target_malformed"
	CategoryTargetUnsupported       ErrorCategory = "target_unsupported"
	CategoryTargetUnavailable       ErrorCategory = "target_unavailable"
	CategoryAdjustableBudget        ErrorCategory = "adjustable_budget"
	CategoryFixedCeiling            ErrorCategory = "fixed_ceiling"
	CategoryPrerequisiteUnavailable ErrorCategory = "prerequisite_unavailable"
	CategoryPolicyDenied            ErrorCategory = "policy_denied"
	CategoryProviderOutcome         ErrorCategory = "provider_outcome"
	CategoryCancelled               ErrorCategory = "cancelled"
	CategoryConflict                ErrorCategory = "conflict"
)

// ProviderOutcomeKind classifies external engine failures distinctly rather than
// collapsing crashes, timeouts, and output caps into one opaque string.
type ProviderOutcomeKind string

const (
	OutcomeLaunchRefusal     ProviderOutcomeKind = "launch_refusal"
	OutcomeTimeout           ProviderOutcomeKind = "timeout"
	OutcomeCancelled         ProviderOutcomeKind = "cancelled"
	OutcomeOutputLimit       ProviderOutcomeKind = "output_limit"
	OutcomeSignal            ProviderOutcomeKind = "signal"
	OutcomeNonZeroExit       ProviderOutcomeKind = "non_zero_exit"
	OutcomeCleanupIncomplete ProviderOutcomeKind = "cleanup_incomplete"
)

// LimitDetail binds an admission refusal to the exact control that stopped work.
type LimitDetail struct {
	ControlKind   string `json:"control_kind"` // "setting" | "parameter" | "fixed_ceiling"
	Setting       string `json:"setting,omitempty"`
	Parameter     string `json:"parameter,omitempty"`
	Unit          string `json:"unit"`
	Effective     int64  `json:"effective_value"`
	Default       int64  `json:"default_value"`
	Minimum       int64  `json:"minimum"`
	Maximum       int64  `json:"maximum"`
	RequiredValue *int64 `json:"required_value,omitempty"`
	Source        string `json:"source,omitempty"`
	AppliesAt     string `json:"applies_at"` // "next_call" | "never"
	AgentEditable bool   `json:"agent_editable"`
}

// ProviderOutcomeDetail carries structured diagnostics for external engine runs.
type ProviderOutcomeDetail struct {
	Engine            string              `json:"engine"`
	Kind              ProviderOutcomeKind `json:"kind"`
	ExitCode          *int                `json:"exit_code,omitempty"`
	Signal            string              `json:"signal,omitempty"`
	StdoutTruncated   bool                `json:"stdout_truncated,omitempty"`
	StderrTruncated   bool                `json:"stderr_truncated,omitempty"`
	StderrExcerpt     string              `json:"stderr_excerpt,omitempty"`
	CleanupIncomplete bool                `json:"cleanup_incomplete,omitempty"`
}

// ErrorDetail is the structured, producer-owned error payload.
type ErrorDetail struct {
	Category        ErrorCategory          `json:"category"`
	Code            string                 `json:"code"`
	Operation       string                 `json:"operation"`
	Message         string                 `json:"message"`
	RetryClass      RetryClass             `json:"retry_class"`
	Remediation     string                 `json:"remediation"`
	AskUserFirst    bool                   `json:"ask_user_first,omitempty"`
	FieldPath       string                 `json:"field_path,omitempty"`
	Limit           *LimitDetail           `json:"limit,omitempty"`
	ProviderOutcome *ProviderOutcomeDetail `json:"provider_outcome,omitempty"`
	ObservedFacts   map[string]any         `json:"observed_facts,omitempty"`
	Candidates      []string               `json:"candidates,omitempty"`
}

// ErrorEnvelope is the wire JSON returned for every command failure.
type ErrorEnvelope struct {
	Status string      `json:"status"`
	Error  ErrorDetail `json:"error"`
}

func (e ErrorDetail) MarshalEnvelope() json.RawMessage {
	raw, err := json.Marshal(ErrorEnvelope{Status: "error", Error: e})
	if err != nil {
		return json.RawMessage(`{"status":"error","error":{"category":"provider_outcome","code":"marshal_failed","message":"failed to encode error","retry_class":"never","remediation":"inspect server logs"}}`)
	}
	return raw
}

func invalidRequestError(op, fieldPath, message, remediation string) *ErrorDetail {
	return &ErrorDetail{
		Category:    CategoryInvalidRequest,
		Code:        "invalid_request",
		Operation:   op,
		Message:     message,
		RetryClass:  ChangeFirst,
		Remediation: remediation,
		FieldPath:   fieldPath,
	}
}

func lookupMissError(op, code, message, remediation string, candidates []string) *ErrorDetail {
	return &ErrorDetail{
		Category:    CategoryLookupMiss,
		Code:        code,
		Operation:   op,
		Message:     message,
		RetryClass:  ChangeFirst,
		Remediation: remediation,
		Candidates:  candidates,
	}
}

func targetUnavailableError(op, message, remediation string) *ErrorDetail {
	return &ErrorDetail{
		Category:    CategoryTargetUnavailable,
		Code:        "target_unavailable",
		Operation:   op,
		Message:     message,
		RetryClass:  ChangeFirst,
		Remediation: remediation,
	}
}

func targetMalformedError(op, format, message, remediation string, observed map[string]any) *ErrorDetail {
	return &ErrorDetail{
		Category:      CategoryTargetMalformed,
		Code:          "target_malformed_" + format,
		Operation:     op,
		Message:       message,
		RetryClass:    NeverRetry,
		Remediation:   remediation,
		ObservedFacts: observed,
	}
}

func targetUnsupportedError(op, message, remediation string, observed map[string]any) *ErrorDetail {
	return &ErrorDetail{
		Category:      CategoryTargetUnsupported,
		Code:          "target_unsupported",
		Operation:     op,
		Message:       message,
		RetryClass:    ChangeFirst,
		Remediation:   remediation,
		ObservedFacts: observed,
	}
}

func adjustableBudgetError(op, message, remediation string, limit LimitDetail) *ErrorDetail {
	limit.AgentEditable = true
	limit.AppliesAt = "next_call"
	return &ErrorDetail{
		Category:    CategoryAdjustableBudget,
		Code:        "adjustable_budget",
		Operation:   op,
		Message:     message,
		RetryClass:  ChangeFirst,
		Remediation: remediation,
		Limit:       &limit,
	}
}

func fixedCeilingError(op, message, remediation string, limit LimitDetail) *ErrorDetail {
	limit.ControlKind = "fixed_ceiling"
	limit.AgentEditable = false
	limit.AppliesAt = "never"
	return &ErrorDetail{
		Category:    CategoryFixedCeiling,
		Code:        "fixed_ceiling",
		Operation:   op,
		Message:     message,
		RetryClass:  ChangeFirst,
		Remediation: remediation,
		Limit:       &limit,
	}
}

func prerequisiteUnavailableError(op, code, message, remediation string) *ErrorDetail {
	return &ErrorDetail{
		Category:     CategoryPrerequisiteUnavailable,
		Code:         code,
		Operation:    op,
		Message:      message,
		RetryClass:   ChangeFirst,
		Remediation:  remediation,
		AskUserFirst: true,
	}
}

func policyDeniedError(op, code, message, remediation string) *ErrorDetail {
	return &ErrorDetail{
		Category:     CategoryPolicyDenied,
		Code:         code,
		Operation:    op,
		Message:      message,
		RetryClass:   NeverRetry,
		Remediation:  remediation,
		AskUserFirst: true,
	}
}

func cancelledError(op string) *ErrorDetail {
	return &ErrorDetail{
		Category:    CategoryCancelled,
		Code:        "cancelled",
		Operation:   op,
		Message:     "operation cancelled before completion",
		RetryClass:  Retryable,
		Remediation: "Retry the request if the inspection is still needed.",
	}
}

func int64Ptr(v int64) *int64 { return &v }
