package delegates

import (
	"encoding/json"
	"strings"

	"github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/wire"
	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

// Whether a delegate's structured handoff can be believed.
//
// A delegate reports what it did as JSON. This decides whether that report is
// well-formed, and then whether it can be taken at face value: one that edited
// files it was not given, or claims "done" with nothing verified, is downgraded
// rather than trusted. Both downgrades exist because the delegate is grading its
// own work.

const (
	StageHandoff uint32 = 5
	EventHandoff uint32 = 6661

	handoffRequestMagic  uint32 = 0x444e4844 /* "DHND" */
	handoffResponseMagic uint32 = 0x564e4844 /* "DHNV" */
	handoffHeaderLen            = 16
	handoffStatusLen            = 32
	handoffErrorLen             = 256
	handoffResponseLen          = 36 + handoffStatusLen*2 + handoffErrorLen
	handoffTextMax              = 1 << 20

	statusNeedsReview = "needs_supervisor_review"
)

// HandoffVerdict mirrors delegate_handoff_validation_t.
type HandoffVerdict struct {
	Valid                   bool
	RepairAttempted         bool
	DoneWithoutVerification bool
	NeedsSupervisorReview   bool
	ChangedFilesCount       int
	OutsideOwnershipCount   int
	PassedTests             int
	CommandsRun             int
	Status                  string
	RawStatus               string
	Error                   string
}

func (v *HandoffVerdict) fail(msg string) {
	v.Error = msg
	v.Status = statusNeedsReview
	v.NeedsSupervisorReview = true
}

func statusAllowed(s string) bool {
	switch s {
	case "done", "partial", "blocked", "failed":
		return true
	}
	return false
}

// countNonEmptyStrings ignores blank entries: a blank names no file and is not
// evidence of one.
func countNonEmptyStrings(raw []any) int {
	n := 0
	for _, item := range raw {
		if s, ok := item.(string); ok && s != "" {
			n++
		}
	}
	return n
}

func containsString(raw []any, needle string) bool {
	if needle == "" {
		return false
	}
	for _, item := range raw {
		if s, ok := item.(string); ok && s == needle {
			return true
		}
	}
	return false
}

// passedTestCount accepts both "passed" and "pass": delegates write either, and
// rejecting one spelling would read a verified run as unverified.
func passedTestCount(raw []any) int {
	n := 0
	for _, item := range raw {
		obj, ok := item.(map[string]any)
		if !ok {
			continue
		}
		if s, ok := obj["status"].(string); ok && (s == "passed" || s == "pass") {
			n++
		}
	}
	return n
}

// outsideOwnedCount counts edits the delegate was not entitled to make: what it
// admitted to, plus anything it changed that its ownership list does not cover
// and it did not already declare. An absent or empty ownership list means
// ownership was never scoped, so only admitted touches count -- inferring
// violations from a missing list would flag every ordinary run.
func outsideOwnedCount(changed, outside, owned []any, ownedPresent bool) int {
	count := countNonEmptyStrings(outside)
	if !ownedPresent || len(owned) == 0 {
		return count
	}
	for _, item := range changed {
		s, ok := item.(string)
		if !ok || s == "" {
			continue
		}
		if !containsString(owned, s) && !containsString(outside, s) {
			count++
		}
	}
	return count
}

func asArray(v any) ([]any, bool) {
	arr, ok := v.([]any)
	return arr, ok
}

// ValidateHandoff parses a delegate's handoff and judges it. ok=false means the
// report is malformed, which is a different thing from a well-formed report that
// must not be trusted; the caller needs those apart.
func ValidateHandoff(text, ownedFilesJSON string, requireVerification bool) (v HandoffVerdict, ok bool) {
	v.Status = statusNeedsReview

	if text == "" {
		v.fail("empty delegate handoff")
		return v, false
	}
	var root map[string]any
	if err := json.Unmarshal([]byte(text), &root); err != nil || root == nil {
		v.fail("handoff is not valid JSON object")
		return v, false
	}
	if s, isString := root["schema_version"].(string); !isString || s != "delegate_result_v1" {
		v.fail("missing schema_version delegate_result_v1")
		return v, false
	}
	status, isString := root["status"].(string)
	if !isString || !statusAllowed(status) {
		v.fail("invalid handoff status")
		return v, false
	}
	v.RawStatus = status
	v.Status = status

	changed, changedOK := asArray(root["changed_files"])
	tests, testsOK := asArray(root["tests"])
	summary, summaryOK := root["summary"].(string)
	supervisor, supervisorPresent := root["supervisor_actions"]
	_, supervisorIsArray := asArray(supervisor)
	if !changedOK || !testsOK || (supervisorPresent && supervisor != nil && !supervisorIsArray) ||
		!summaryOK || strings.TrimSpace(summary) == "" {
		v.fail("handoff missing required fields")
		return v, false
	}

	commands, _ := asArray(root["commands_run"])
	outside, _ := asArray(root["outside_ownership_touches"])
	v.ChangedFilesCount = countNonEmptyStrings(changed)
	v.CommandsRun = len(commands)
	v.PassedTests = passedTestCount(tests)

	var owned []any
	ownedPresent := false
	if ownedFilesJSON != "" {
		if err := json.Unmarshal([]byte(ownedFilesJSON), &owned); err == nil {
			ownedPresent = true
		}
	}
	v.OutsideOwnershipCount = outsideOwnedCount(changed, outside, owned, ownedPresent)

	v.Valid = true
	switch {
	case v.OutsideOwnershipCount > 0:
		v.Status = statusNeedsReview
		v.Error = "handoff touched files outside owned_files"
		v.NeedsSupervisorReview = true
	case v.RawStatus == "done" && requireVerification && v.PassedTests == 0:
		// A delegate grading its own work does not get to call it done with
		// nothing green. Downgraded, not rejected: the work may be fine, but it
		// is unverified and must be read that way.
		v.Status = "partial"
		v.Error = "status=done without passed focused verification; downgraded to partial"
		v.DoneWithoutVerification = true
	}
	return v, true
}

func handleHandoff(invocation ring.ModuleInvocation, request []byte) ([]byte, ring.ModuleStatus) {
	if len(request) < handoffHeaderLen || request[4] != wireVersion || request[5] > 1 {
		return nil, ring.ModuleStatusInvalidRequest
	}
	r := wire.NewReader(request, 0)
	if r.U32() != handoffRequestMagic {
		return nil, ring.ModuleStatusInvalidRequest
	}
	r.Skip(4)
	textLen := r.Count(handoffTextMax)
	ownedLen := r.Count(handoffTextMax)
	if r.Bad() || r.Remaining() != textLen+ownedLen {
		return nil, ring.ModuleStatusInvalidRequest
	}
	if invocation.Cancelled() {
		return nil, ring.ModuleStatusCancelled
	}

	verdict, _ := ValidateHandoff(r.FixedStr(textLen), r.FixedStr(ownedLen), request[5] == 1)

	// A malformed handoff is a verdict, not a transport failure: the caller
	// needs the reason, and the reason travels in the body.
	w := wire.NewWriter(handoffResponseLen)
	w.U32(handoffResponseMagic)
	w.BoolU32(verdict.Valid)
	w.BoolU32(verdict.RepairAttempted)
	w.BoolU32(verdict.DoneWithoutVerification)
	w.BoolU32(verdict.NeedsSupervisorReview)
	w.U32(uint32(verdict.ChangedFilesCount))
	w.U32(uint32(verdict.OutsideOwnershipCount))
	w.U32(uint32(verdict.PassedTests))
	w.U32(uint32(verdict.CommandsRun))
	w.FixedStr(verdict.Status, handoffStatusLen)
	w.FixedStr(verdict.RawStatus, handoffStatusLen)
	w.FixedStr(verdict.Error, handoffResponseLen-36-2*handoffStatusLen)
	return w.Buf, ring.ModuleStatusOK
}
