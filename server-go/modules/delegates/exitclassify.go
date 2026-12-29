package delegates

import (
	"encoding/json"
	"fmt"
	"strings"
)

const (
	ExitModeSuccess         = "success"
	ExitModeStallNoWrites   = "stall/no-writes"
	ExitModeStallSlowWrites = "stall/slow-writes"
	ExitModeMaxTurns        = "max-turns"
	ExitModeNoProgress      = "no-progress/retrieval-loop"
	ExitModeDriftPreflight  = "drift/pre-flight"
	ExitModeDriftBranch     = "drift/branch"
	ExitModeCancelled       = "cancelled"
	ExitModeUnknown         = "unknown"
)

// ExitClassifyRequest holds the run metrics used to classify why a delegate exited.
// HadWrites follows the C tri-state contract: -1 unknown, 0 observed none, >0 observed writes.
type ExitClassifyRequest struct {
	Version           int    `json:"version"`
	Role              string `json:"role"`
	Turns             int    `json:"turns"`
	ToolCalls         int    `json:"tool_calls"`
	Success           bool   `json:"success"`
	HadWrites         int    `json:"had_writes"`
	WriteEnforceFired bool   `json:"write_enforce_fired"`
	MaxTurnsLimit     int    `json:"max_turns_limit"`
	Error             string `json:"error,omitempty"`
}

// ExitClassifyResult is the structured classification, operator lesson, and valid
// JSON evidence produced from a finished delegate run.
type ExitClassifyResult struct {
	FailureMode string  `json:"failure_mode"`
	Lesson      string  `json:"lesson"`
	Evidence    string  `json:"evidence"`
	Confidence  float64 `json:"confidence"`
}

func marshalEvidence(fields map[string]any) string {
	encoded, err := json.Marshal(fields)
	if err != nil {
		return "{}"
	}
	return string(encoded)
}

func hadWritesValue(hw int) any {
	if hw < 0 {
		return nil
	}
	return hw > 0
}

func errorEvidence(req ExitClassifyRequest, includeTools, noWrites bool) string {
	errText := req.Error
	if errText == "" {
		errText = "unknown"
	}
	fields := map[string]any{
		"error":        errText,
		"turns":        req.Turns,
		"had_writes":   hadWritesValue(req.HadWrites),
		"verification": "ungraded",
	}
	if includeTools {
		fields["tool_calls"] = req.ToolCalls
	}
	if req.MaxTurnsLimit > 0 {
		fields["max_turns"] = req.MaxTurnsLimit
	}
	if req.WriteEnforceFired {
		fields["write_enforce"] = true
	}
	if noWrites {
		fields["write_progress"] = "none_in_observed_guard_window"
	}
	return marshalEvidence(fields)
}

// ClassifyExit determines what a finished delegate run means for learning and
// audit. Evidence is always encoded with json.Marshal so arbitrary quotes or
// newlines in error text never corrupt downstream JSON parsers.
func ClassifyExit(req ExitClassifyRequest) ExitClassifyResult {
	role := req.Role
	if role == "" {
		role = "unknown"
	}

	if !req.Success {
		errText := req.Error
		switch {
		case errText != "" && strings.Contains(errText, "no-progress circuit breaker"):
			return ExitClassifyResult{
				FailureMode: ExitModeNoProgress,
				Confidence:  0.95,
				Lesson: "A write-capable delegate repeatedly retrieved repository context without " +
					"editing. On a similar goal, start from a concrete defect hypothesis and " +
					"attempt the smallest justified edit or decisive test before broadening " +
					"exploration.",
				Evidence: errorEvidence(req, true, true),
			}
		case req.WriteEnforceFired && req.HadWrites == 0:
			conf := 0.6
			if req.Turns >= 14 {
				conf = 0.9
			}
			return ExitClassifyResult{
				FailureMode: ExitModeStallNoWrites,
				Confidence:  conf,
				Lesson: fmt.Sprintf(
					"Delegate stalled with zero writes after %d turns in role '%s'. "+
						"Ensure the task is actionable and files are writable. "+
						"Break large tasks into smaller sub-delegations.",
					req.Turns, role),
				Evidence: errorEvidence(req, true, false),
			}
		case req.WriteEnforceFired && req.HadWrites > 0:
			return ExitClassifyResult{
				FailureMode: ExitModeStallSlowWrites,
				Confidence:  0.6,
				Lesson: fmt.Sprintf(
					"Delegate was slow to produce writes (%d turns) in role '%s'. "+
						"Consider tightening the prompt to require early writes.",
					req.Turns, role),
				Evidence: errorEvidence(req, true, false),
			}
		case req.MaxTurnsLimit > 0 && req.Turns >= req.MaxTurnsLimit:
			conf := 0.6
			if req.HadWrites == 0 {
				conf = 0.85
			}
			return ExitClassifyResult{
				FailureMode: ExitModeMaxTurns,
				Confidence:  conf,
				Lesson: fmt.Sprintf(
					"Delegate hit max-turns limit (%d/%d) in role '%s'. "+
						"Task may be too complex for the turn budget. "+
						"Split into smaller delegations or increase max_turns.",
					req.Turns, req.MaxTurnsLimit, role),
				Evidence: errorEvidence(req, true, false),
			}
		case errText != "" && strings.Contains(errText, "drift"):
			mode := ExitModeDriftBranch
			if strings.Contains(errText, "pre-flight") || strings.Contains(errText, "preflight") {
				mode = ExitModeDriftPreflight
			}
			return ExitClassifyResult{
				FailureMode: mode,
				Confidence:  0.6,
				Lesson: fmt.Sprintf(
					"Delegate drifted from expected state in role '%s'. "+
						"Ground the prompt with current file contents or diff evidence.",
					role),
				Evidence: errorEvidence(req, false, false),
			}
		case errText != "" && strings.Contains(errText, "cancel"):
			return ExitClassifyResult{
				FailureMode: ExitModeCancelled,
				Confidence:  0.6,
				Lesson: fmt.Sprintf(
					"Delegate was cancelled in role '%s' after %d turns. "+
						"Ensure the task can complete within the timeout.",
					role, req.Turns),
				Evidence: errorEvidence(req, false, false),
			}
		default:
			msg := errText
			if msg == "" {
				msg = "unknown error"
			}
			return ExitClassifyResult{
				FailureMode: ExitModeUnknown,
				Confidence:  0.6,
				Lesson:      fmt.Sprintf("Delegate failed in role '%s' after %d turns: %s", role, req.Turns, msg),
				Evidence:    errorEvidence(req, true, false),
			}
		}
	}

	return ExitClassifyResult{
		FailureMode: ExitModeSuccess,
		Confidence:  0.6,
		Lesson: fmt.Sprintf(
			"Delegate process completed in role '%s' in %d turns with %d tool calls. "+
				"Task correctness remains ungraded.",
			role, req.Turns, req.ToolCalls),
		Evidence: marshalEvidence(map[string]any{
			"turns":        req.Turns,
			"tool_calls":   req.ToolCalls,
			"had_writes":   hadWritesValue(req.HadWrites),
			"verification": "ungraded",
		}),
	}
}
