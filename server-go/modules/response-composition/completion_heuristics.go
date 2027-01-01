package responsecomposition

import (
	"bytes"
	"encoding/json"
	"strings"
)

func containsAny(lower string, needles []string) bool {
	for _, needle := range needles {
		if strings.Contains(lower, needle) {
			return true
		}
	}
	return false
}

func equalsAny(lower string, candidates []string) bool {
	for _, c := range candidates {
		if lower == c {
			return true
		}
	}
	return false
}

func startsWithAny(lower string, prefixes []string) bool {
	for _, p := range prefixes {
		if strings.HasPrefix(lower, p) {
			return true
		}
	}
	return false
}

func isWordByte(b byte) bool {
	return (b >= 'a' && b <= 'z') || (b >= 'A' && b <= 'Z') || (b >= '0' && b <= '9') || b == '_'
}

func hasWordCI(lowerHaystack, lowerNeedle string) bool {
	if lowerHaystack == "" || lowerNeedle == "" {
		return false
	}
	for offset := 0; offset < len(lowerHaystack); {
		idx := strings.Index(lowerHaystack[offset:], lowerNeedle)
		if idx < 0 {
			return false
		}
		pos := offset + idx
		if pos == 0 || !isWordByte(lowerHaystack[pos-1]) {
			return true
		}
		offset = pos + 1
	}
	return false
}

func nameIsEdit(name string) bool {
	lower := strings.ToLower(name)
	return containsAny(lower, editToolSubstrings) || equalsAny(lower, editToolExact)
}

func nameIsTodo(name string) bool {
	return equalsAny(strings.ToLower(name), todoToolExact)
}

func nameIsShell(name string) bool {
	return equalsAny(strings.ToLower(name), shellToolExact)
}

func nameIsDelegate(name string) bool {
	return equalsAny(strings.ToLower(name), delegateToolExact)
}

func bytesContainsFoldASCII(haystack []byte, lowerNeedle string) bool {
	n := len(lowerNeedle)
	if n == 0 {
		return true
	}
	if n > len(haystack) {
		return false
	}
	first := lowerNeedle[0]
	for i := 0; i <= len(haystack)-n; i++ {
		c := haystack[i]
		if c >= 'A' && c <= 'Z' {
			c += 'a' - 'A'
		}
		if c != first {
			continue
		}
		matched := true
		for j := 1; j < n; j++ {
			b := haystack[i+j]
			if b >= 'A' && b <= 'Z' {
				b += 'a' - 'A'
			}
			if b != lowerNeedle[j] {
				matched = false
				break
			}
		}
		if matched {
			return true
		}
	}
	return false
}

func rawJSONHasAnyCI(raw json.RawMessage, needles []string) bool {
	if len(raw) == 0 {
		return false
	}
	// Fast path: when raw JSON has no \uXXXX escapes, no marker can appear in
	// any decoded string value unless it also appears in the raw bytes.
	if bytes.Index(raw, []byte(`\u`)) < 0 {
		found := false
		for _, needle := range needles {
			if bytesContainsFoldASCII(raw, needle) {
				found = true
				break
			}
		}
		if !found {
			return false
		}
	}
	var parsed any
	if err := json.Unmarshal(raw, &parsed); err != nil {
		return false
	}
	return anyHasTextCI(parsed, needles)
}

func anyHasTextCI(v any, needles []string) bool {
	switch node := v.(type) {
	case string:
		return containsAny(strings.ToLower(node), needles)
	case []any:
		for _, item := range node {
			if anyHasTextCI(item, needles) {
				return true
			}
		}
	case map[string]any:
		for _, val := range node {
			if anyHasTextCI(val, needles) {
				return true
			}
		}
	}
	return false
}

func blockIsEdit(b CompletionBlock) bool {
	return nameIsEdit(b.Name) || rawJSONHasAnyCI(b.Input, shellEditMarkers)
}

func blockIsEditWithParsed(b CompletionBlock, inputObj map[string]any) bool {
	if nameIsEdit(b.Name) {
		return true
	}
	if inputObj != nil {
		return anyHasTextCI(inputObj, shellEditMarkers)
	}
	return rawJSONHasAnyCI(b.Input, shellEditMarkers)
}

func blockIsCompletion(b CompletionBlock) bool {
	return strings.HasPrefix(b.ID, completionCallPrefix)
}

func stripInjectedUserPrefix(text string) string {
	p := text
	for {
		p = strings.TrimLeft(p, " \t\r\n\v\f")
		stripped := false
		for _, tag := range injectedTags {
			if strings.HasPrefix(p, tag.open) && len(p) > len(tag.open) {
				next := p[len(tag.open)]
				if next == '>' || next == ' ' || next == '\t' || next == '\n' || next == '\r' {
					end := strings.Index(p[len(tag.open):], tag.close)
					if end < 0 {
						return ""
					}
					p = p[len(tag.open)+end+len(tag.close):]
					stripped = true
					break
				}
			}
		}
		if !stripped {
			break
		}
	}
	return p
}

func promptIsActionable(prompt string) bool {
	trimmed := strings.TrimSpace(prompt)
	if len(trimmed) < 6 {
		return false
	}
	lower := strings.ToLower(trimmed)
	if len(trimmed) <= 20 && startsWithAny(lower, promptAcks) {
		return false
	}
	hasAction := false
	for _, a := range promptActions {
		if hasWordCI(lower, a) {
			hasAction = true
			break
		}
	}
	if (startsWithAny(lower, promptReadonlyStarts) || strings.HasSuffix(trimmed, "?")) && !hasAction {
		return false
	}
	if hasAction {
		return true
	}
	if (strings.Contains(trimmed, "\n1.") || strings.Contains(trimmed, "\n- ")) &&
		(strings.Contains(trimmed, "\n2.") || strings.Index(trimmed, "\n- ") != strings.LastIndex(trimmed, "\n- ")) {
		return true
	}
	return false
}

func resultIndicatesFailure(text string, isError bool) bool {
	if isError {
		return true
	}
	if text == "" {
		return false
	}
	lower := strings.ToLower(text)
	for _, marker := range []string{"exit code:", "exit status "} {
		if idx := strings.Index(lower, marker); idx >= 0 {
			rest := strings.TrimLeft(lower[idx+len(marker):], " \t")
			if rest != "" {
				neg := false
				if rest[0] == '-' {
					neg = true
					rest = rest[1:]
				}
				val := 0
				digits := 0
				for digits < len(rest) && rest[digits] >= '0' && rest[digits] <= '9' {
					val = val*10 + int(rest[digits]-'0')
					digits++
				}
				if digits > 0 && (val != 0 || neg) {
					return true
				}
			}
		}
	}
	for _, sig := range []string{
		"make: ***", "Assertion `", "Assertion failed", "FAILED (",
		"FAILED\n", "--- FAIL:", "error[E", "SyntaxError:",
	} {
		if strings.Contains(text, sig) {
			return true
		}
	}
	return false
}

func delegateResultIndicatesFailure(text string, isError bool) bool {
	if isError {
		return true
	}
	trimmed := strings.TrimSpace(text)
	if trimmed == "" || !strings.HasPrefix(trimmed, "{") {
		return false
	}
	var obj map[string]any
	if err := json.Unmarshal([]byte(trimmed), &obj); err != nil {
		return false
	}
	status, _ := obj["status"].(string)
	switch strings.ToLower(strings.TrimSpace(status)) {
	case "failed", "blocked", "block", "error":
		return true
	}
	return false
}

func findStubInText(text string) (string, bool) {
	if text == "" {
		return "", false
	}
	lowerAll := strings.ToLower(text)
	if !containsAny(lowerAll, stubMarkers) {
		return "", false
	}
	for _, rawLine := range strings.Split(text, "\n") {
		trimmed := strings.TrimSpace(rawLine)
		if trimmed == "" || strings.HasPrefix(trimmed, "-") {
			continue
		}
		if containsAny(strings.ToLower(rawLine+"\n"), stubMarkers) {
			if len(trimmed) > 140 {
				trimmed = trimmed[:140]
			}
			return trimmed, true
		}
	}
	return "", false
}

func textDeclaresBlocker(text string) bool {
	return containsAny(strings.ToLower(text), blockerPhrases)
}

func responseIsPrematurePunt(text string, allowZeroEditPlan bool) bool {
	if text == "" {
		return false
	}
	lowerAll := strings.ToLower(text)
	if containsAny(lowerAll, userPuntPhrases) {
		return true
	}

	inFence := false
	fencedCmds := 0
	futureIntent := false
	proseLines := 0
	lastProseLower := ""

	for _, rawLine := range strings.Split(text, "\n") {
		trimmed := strings.TrimSpace(rawLine)
		if strings.HasPrefix(trimmed, "```") {
			inFence = !inFence
			continue
		}
		if trimmed == "" {
			continue
		}
		lowerLine := strings.ToLower(trimmed)
		if inFence {
			if startsWithAny(lowerLine, fencedCmdStarts) {
				fencedCmds++
			}
		} else {
			proseLines++
			lastProseLower = lowerLine
			if startsWithAny(lowerLine, futureIntentStarts) && containsAny(lowerLine, actionVerbs) {
				futureIntent = true
			}
		}
	}

	if futureIntent && fencedCmds > 0 && proseLines <= 3 {
		return true
	}
	if lastProseLower != "" && startsWithAny(lastProseLower, trailingNextStarts) &&
		containsAny(lastProseLower, actionVerbs) {
		return true
	}
	if allowZeroEditPlan && containsAny(lowerAll, planOnlyPhrases) {
		return true
	}
	return false
}

func responseIsPassiveWait(text string) bool {
	if text == "" {
		return false
	}
	return containsAny(strings.ToLower(text), passiveWaitPhrases)
}

func nameIsGitPR(name string) bool {
	lower := strings.ToLower(name)
	return lower == "git_pr" || lower == "aimee_git_pr" || lower == "git.pr"
}

func toolIsBackgroundWatcher(name string, inputObj map[string]any) bool {
	lower := strings.ToLower(name)
	if strings.Contains(lower, "automation") || strings.Contains(lower, "schedule") || strings.Contains(lower, "cron") {
		return true
	}
	if nameIsGitPR(name) && inputObj != nil {
		if action, _ := inputObj["action"].(string); strings.EqualFold(action, "watch") {
			return true
		}
	}
	if inputObj != nil {
		if bg, ok := inputObj["background"].(bool); ok && bg {
			return true
		}
		if bg, ok := inputObj["run_in_background"].(bool); ok && bg {
			return true
		}
		if nameIsShell(name) {
			cmd := strings.ToLower(firstStringField(inputObj, []string{"command", "cmd"}))
			if strings.Contains(cmd, "git pr watch") ||
				(strings.Contains(cmd, "aimee delegate") && strings.Contains(cmd, "--background")) {
				return true
			}
		}
	}
	return false
}

func resultIndicatesPendingPRChecks(text string, isError bool) bool {
	if isError || text == "" {
		return false
	}
	return containsAny(strings.ToLower(text), pendingStatusCues)
}

func responseConfirmsRelatedDefect(text string) bool {
	lower := strings.ToLower(text)
	return containsAny(lower, relatedDefectPhrases) ||
		(strings.Contains(lower, "same") && strings.Contains(lower, "pattern"))
}

func responseDefersRepair(text string) bool {
	return containsAny(strings.ToLower(text), deferRepairPhrases)
}

type editedFileState struct {
	path        string
	hasStub     bool
	stubExcerpt string
}

type verifyCallState struct {
	id     string
	cmd    string
	msgIdx int
}

type delegateCallState struct {
	id     string
	name   string
	msgIdx int
}

type prCallState struct {
	id     string
	kind   string // "checks" or "merge"
	desc   string
	msgIdx int
}

type transcriptState struct {
	lastUserIdx                    int
	userPrompt                     string
	userPromptActionable           bool
	userRequestsVerification       bool
	hasEditAny                     bool
	hasEditSinceUser               bool
	lastEditIdx                    int
	completionCallsAny             int
	completionCallsSinceUser       int
	realToolCallsSinceLastComplete int
	lastCompletionID               string
	openTodos                      []string
	editedFiles                    []editedFileState
	verifyCalls                    []verifyCallState
	lastVerifyIdx                  int
	lastVerifyFailed               bool
	lastVerifyCmd                  string
	delegateCalls                  []delegateCallState
	lastDelegateIdx                int
	lastDelegateFailed             bool
	lastDelegateTool               string
	prCalls                        []prCallState
	hasPendingPRChecks             bool
	pendingPRDesc                  string
	lastToolWasBackground          bool
}

func extractToolResultText(b CompletionBlock) string {
	if b.Text != "" {
		return b.Text
	}
	if len(b.Result) == 0 {
		return ""
	}
	var parsed any
	if err := json.Unmarshal(b.Result, &parsed); err != nil {
		return string(b.Result)
	}
	switch v := parsed.(type) {
	case string:
		return v
	case []any:
		var out strings.Builder
		for _, item := range v {
			switch sub := item.(type) {
			case string:
				out.WriteString(sub)
			case map[string]any:
				if t, ok := sub["text"].(string); ok {
					out.WriteString(t)
				}
			}
		}
		return out.String()
	case map[string]any:
		if s := firstStringField(v, []string{"content", "output", "text"}); s != "" {
			return s
		}
		return string(b.Result)
	}
	return ""
}

func firstStringField(obj map[string]any, keys []string) string {
	for _, k := range keys {
		if v, ok := obj[k].(string); ok && v != "" {
			return v
		}
	}
	return ""
}
