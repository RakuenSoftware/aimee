package responsecomposition

import (
	"encoding/json"
	"strings"
)

const completionCallPrefix = "call_aimee_completion_"

// CompletionBlock mirrors the canonical IR block fields needed to evaluate
// completion quality across OpenAI Chat, OpenAI Responses, and Anthropic Messages.
type CompletionBlock struct {
	Type     string          `json:"type"`
	Text     string          `json:"text,omitempty"`
	Platform bool            `json:"platform,omitempty"`
	ID       string          `json:"id,omitempty"`
	Name     string          `json:"name,omitempty"`
	Input    json.RawMessage `json:"input,omitempty"`
	Result   json.RawMessage `json:"result,omitempty"`
	IsError  bool            `json:"is_error,omitempty"`
}

// CompletionMessage is one canonical IR message in the conversation transcript.
type CompletionMessage struct {
	Role   string            `json:"role"`
	Blocks []CompletionBlock `json:"blocks"`
}

// CompletionRequest is the JSON wire payload sent to StageCompletion.
type CompletionRequest struct {
	Version          uint32              `json:"version"`
	Op               string              `json:"op"`
	MaxContinuations int                 `json:"max_continuations"`
	JudgeGaps        string              `json:"judge_gaps,omitempty"`
	ResponseText     string              `json:"response_text,omitempty"`
	Messages         []CompletionMessage `json:"messages"`
}

// CompletionResponse is the JSON wire payload returned by StageCompletion.
type CompletionResponse struct {
	Version           uint32 `json:"version"`
	Armed             bool   `json:"armed,omitempty"`
	ReasonTag         string `json:"reason_tag,omitempty"`
	NeedsJudge        bool   `json:"needs_judge,omitempty"`
	UserPrompt        string `json:"user_prompt,omitempty"`
	TranscriptSummary string `json:"transcript_summary,omitempty"`
	Policy            string `json:"policy,omitempty"`
}

const completionPolicySiblings = "<aimee-completion-policy>The preceding response confirmed matching production defects " +
	"during an active repair but deferred them. Treat a production instance you independently " +
	"confirmed as the same defect as part of the repair unless the user explicitly excluded it. " +
	"Your next response must use the available tools to complete every such instance and " +
	"validate the full repair before responding. Preserve the existing success-path contract " +
	"and avoid unrelated behavior changes. Do not ask permission and do not present known " +
	"matching defects as optional follow-up.</aimee-completion-policy>"

var (
	editToolSubstrings = []string{"apply_patch", "edit_file", "write_file", "str_replace"}
	editToolExact      = []string{"edit", "write", "multiedit", "notebookedit", "patch", "replace"}
	todoToolExact      = []string{"todowrite", "todo_write", "write_todos"}
	shellToolExact     = []string{
		"exec_command", "bash", "shell", "run_command",
		"terminal", "execute_command", "run_shell_command",
	}
	delegateToolExact = []string{
		"delegate", "delegate_run", "delegate_wait", "delegate_batch",
		"roundtable", "roundtable_review", "review_panel",
	}
	shellEditMarkers = []string{"apply_patch", "sed -i", "perl -pi", "cat >", "tee "}

	promptAcks = []string{
		"thanks", "thank you", "looks good", "lgtm", "sounds good", "got it", "great", "awesome",
	}
	promptActions = []string{
		"implement", "fix ", "fix\n", "build ", "refactor", "add ", "create ",
		"write ", "edit ", "update ", "modify ", "migrate", "wire ", "remove ",
		"delete ", "replace ", "debug ", "resolve ", "complete ", "finish ", "do all",
		"do it", "set up", "configure", "convert ", "extract ", "integrate", "enforce ",
		"make sure", "ensure ", "clean up", "rename ", "split ", "merge ", "upgrade ",
		"patch ", "repair ", "run tests", "verify ", "automate", "make it ",
		"deploy", "publish", "ship ", "monitor ", "watch ", "keep going", "continue ",
	}
	promptReadonlyStarts = []string{
		"what ", "why ", "how does ", "how do ", "how can ", "where ", "who ",
		"when ", "which ", "explain ", "describe ", "summarize ", "list ", "show me ",
		"tell me ", "review ", "is there ", "are there ", "does ", "do we ",
	}
	verifyPromptCues = []string{"test", "verify", "build", "compile", "lint", "ctest", "pytest", "pass"}
	verifyCmdCues    = []string{
		"make", "cmake", "ctest", "pytest", "cargo test", "cargo build", "cargo check",
		"go test", "go build", "npm test", "npm run ", "bun test", "vitest", "jest",
		"mypy", "ruff", "eslint", "tsc", "unit-test", "test_", "./test",
		"gcc ", "clang ", "ninja",
	}
	stubMarkers = []string{
		"todo:", "fixme:", "notimplementederror", "unimplemented!()", "todo!()",
		"raise notimplementederror", "// ... rest of", "/* ... */", "/* todo",
		"// todo\n", "# todo\n", "# fixme",
	}
	blockerPhrases = []string{
		"blocked by", "i am blocked", "i'm blocked", "cannot proceed",
		"can't proceed", "permission denied", "unable to access", "unable to run",
		"not authorized", "missing credentials", "requires human", "human approval",
		"needs your input", "need your decision", "which option do you",
	}
	actionVerbs = []string{
		"inspect", "read", "check", "explore", "run",
		"search", "edit", "update", "fix", "test",
		"verify", "build", "write", "create", "modify",
		"refactor", "debug", "implement", "investigate", "apply",
		"patch", "execute", "add", "remove",
	}
	userPuntPhrases = []string{
		"next, you can run", "next you can run", "you can now run", "you should now run",
		"you will need to finish", "you'll need to finish", "you will need to implement",
		"you'll need to implement", "you will need to update", "you'll need to update",
		"remaining steps to complete", "left as an exercise", "to finish this, you",
		"to complete this, you", "please run the tests to verify",
		"would you like me to continue", "would you like me to proceed",
		"want me to continue", "want me to proceed", "shall i continue", "shall i proceed",
		"let me know if you want me to", "let me know if you'd like me to",
		"if you'd like me to continue", "if you want me to continue",
	}
	trailingNextStarts = []string{
		"i'll now ", "i will now ", "next, i'll ", "next i'll ", "next, i will ",
		"next i will ", "now i'll ", "now, i'll ", "now i will ", "now, i will ",
		"let me now ", "next, let me ", "next let me ", "now let me ", "i am going to ",
		"i'm going to ", "first, i'll ", "first i'll ",
	}
	futureIntentStarts = []string{"i'll ", "i will ", "i'm going to ", "i am going to "}
	fencedCmdStarts    = []string{
		"make ", "cmake ", "git ", "rg ", "grep ", "sed ", "pytest ",
		"cargo ", "go test", "npm ", "bun ", "python", "./",
	}
	planOnlyPhrases = []string{
		"here is the plan", "here's the plan", "implementation plan:", "proposed plan:",
		"steps to implement:", "i would recommend updating", "to implement this, we",
	}
	passiveWaitPhrases = []string{
		"waiting on the pr", "waiting for the pr", "waiting on pr #", "waiting for pr #",
		"waiting on pr ", "waiting for pr ",
		"waiting on ci", "waiting for ci", "waiting on the ci", "waiting for the ci",
		"waiting for checks", "waiting on checks", "waiting for the checks", "waiting on the checks",
		"waiting for ci checks", "waiting on ci checks", "waiting for pr checks", "waiting on pr checks",
		"waiting for github actions", "waiting on github actions",
		"waiting for the build", "waiting on the build",
		"waiting for the deploy", "waiting on the deploy",
		"waiting for the workflow", "waiting on the workflow",
		"waiting for the pipeline", "waiting on the pipeline",
		"waiting for tests to finish", "waiting for the tests to finish",
		"waiting for the image", "waiting for ghcr",
		"checks are still pending", "checks are still running", "checks are pending",
		"ci is still running", "ci is still pending", "ci checks are running", "ci checks are pending",
		"pr checks are running", "pr checks are pending",
		"build is still running", "pipeline is still running", "workflow is still running",
		"i'll wait for", "i will wait for", "let's wait for",
		"pausing here until", "pause here until", "standing by until", "sitting tight until",
		"check back once", "check back when", "check back later",
		"report back once", "report back when",
		"once ci passes", "once checks pass", "once the checks pass",
		"once the pr passes", "once the build finishes", "once ci finishes",
		"when ci finishes", "when the checks finish",
	}
	prCheckCmdCues = []string{
		"git pr checks", "gh pr checks", "gh run list", "gh run view", "gh run watch",
	}
	prMergeCmdCues = []string{
		"git pr merge", "gh pr merge",
	}
	pendingStatusCues = []string{
		"\tpending\t", "\tin_progress\t", "\tqueued\t",
		"\"status\":\"pending\"", "\"status\":\"in_progress\"", "\"status\":\"queued\"",
		"\"state\":\"pending\"", "checks are pending", "in_progress",
	}
	relatedDefectPhrases = []string{
		"related finding", "related issue", "same issue", "same defect",
		"same bug", "same vulnerability", "also vulnerable", "other vulnerable",
	}
	deferRepairPhrases = []string{
		"not changed", "not touched", "left unchanged", "left unresolved", "want me to",
		"if you want", "if you'd like", "optional follow-up", "follow-up", "follow up",
	}
	injectedTags = []struct{ open, close string }{
		{"<aimee-persona", "</aimee-persona>"},
		{"<aimee-memory", "</aimee-memory>"},
		{"<aimee-context", "</aimee-context>"},
		{"<aimee-tool-policy", "</aimee-tool-policy>"},
		{"<aimee-completion-policy", "</aimee-completion-policy>"},
		{"<system-reminder", "</system-reminder>"},
	}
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

func rawJSONHasAnyCI(raw json.RawMessage, needles []string) bool {
	if len(raw) == 0 {
		return false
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
	id      string
	kind    string // "checks" or "merge"
	desc    string
	msgIdx  int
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

func analyzeTranscript(messages []CompletionMessage) transcriptState {
	st := transcriptState{
		lastUserIdx:     -1,
		lastEditIdx:     -1,
		lastVerifyIdx:   -1,
		lastDelegateIdx: -1,
	}

	for i, m := range messages {
		if m.Role != "user" {
			continue
		}
		var parts []string
		for _, b := range m.Blocks {
			if b.Type != "text" || b.Text == "" || b.Platform {
				continue
			}
			human := stripInjectedUserPrefix(b.Text)
			if human != "" {
				parts = append(parts, human)
			}
		}
		if len(parts) > 0 {
			st.lastUserIdx = i
			st.userPrompt = strings.Join(parts, "\n")
		}
	}

	if st.userPrompt != "" {
		st.userPromptActionable = promptIsActionable(st.userPrompt)
		st.userRequestsVerification = containsAny(strings.ToLower(st.userPrompt), verifyPromptCues)
	}

	pathKeys := []string{"file_path", "filePath", "path", "notebook_path"}
	writeKeys := []string{"content", "new_string", "newString", "new_source", "patch", "command", "cmd"}
	cmdKeys := []string{"command", "cmd"}

	for i, m := range messages {
		afterUser := st.lastUserIdx < 0 || i > st.lastUserIdx
		for _, b := range m.Blocks {
			if b.Type == "tool_use" && m.Role == "assistant" {
				if blockIsCompletion(b) {
					st.completionCallsAny++
					st.lastCompletionID = b.ID
					if afterUser {
						st.completionCallsSinceUser++
						st.realToolCallsSinceLastComplete = 0
					}
					continue
				}
				isEdit := blockIsEdit(b)
				if isEdit {
					st.hasEditAny = true
				}
				if !afterUser {
					continue
				}
				if st.completionCallsSinceUser > 0 {
					st.realToolCallsSinceLastComplete++
				}

				var inputObj map[string]any
				if len(b.Input) > 0 {
					_ = json.Unmarshal(b.Input, &inputObj)
				}
				st.lastToolWasBackground = toolIsBackgroundWatcher(b.Name, inputObj)

				if nameIsTodo(b.Name) && inputObj != nil {
					if todosRaw, ok := inputObj["todos"].([]any); ok {
						st.openTodos = st.openTodos[:0]
						for _, item := range todosRaw {
							todo, ok := item.(map[string]any)
							if !ok {
								continue
							}
							status, _ := todo["status"].(string)
							sl := strings.ToLower(status)
							if sl == "completed" || sl == "done" || sl == "cancelled" || sl == "canceled" {
								continue
							}
							content, _ := todo["content"].(string)
							if content == "" {
								content, _ = todo["title"].(string)
							}
							if content == "" {
								continue
							}
							if len(content) > 160 {
								content = content[:160]
							}
							if status != "" {
								st.openTodos = append(st.openTodos, "["+status+"] "+content)
							} else {
								st.openTodos = append(st.openTodos, content)
							}
						}
					}
				}

				if isEdit {
					st.hasEditSinceUser = true
					st.lastEditIdx = i
					if inputObj != nil {
						path := firstStringField(inputObj, pathKeys)
						if path == "" {
							path = "(edited-file)"
						}
						written := firstStringField(inputObj, writeKeys)
						idx := -1
						for k := range st.editedFiles {
							if st.editedFiles[k].path == path {
								idx = k
								break
							}
						}
						if idx < 0 {
							st.editedFiles = append(st.editedFiles, editedFileState{path: path})
							idx = len(st.editedFiles) - 1
						}
						if written != "" {
							if ex, ok := findStubInText(written); ok {
								st.editedFiles[idx].hasStub = true
								st.editedFiles[idx].stubExcerpt = ex
							} else {
								st.editedFiles[idx].hasStub = false
								st.editedFiles[idx].stubExcerpt = ""
							}
						}
					}
				}

				if nameIsShell(b.Name) && inputObj != nil {
					cmd := firstStringField(inputObj, cmdKeys)
					lowerCmd := strings.ToLower(cmd)
					if cmd != "" && containsAny(lowerCmd, verifyCmdCues) {
						st.verifyCalls = append(st.verifyCalls, verifyCallState{id: b.ID, cmd: cmd, msgIdx: i})
						st.lastVerifyIdx = i
						st.lastVerifyCmd = cmd
					}
					if cmd != "" && containsAny(lowerCmd, prCheckCmdCues) {
						st.prCalls = append(st.prCalls, prCallState{id: b.ID, kind: "checks", desc: cmd, msgIdx: i})
					} else if cmd != "" && containsAny(lowerCmd, prMergeCmdCues) {
						st.prCalls = append(st.prCalls, prCallState{id: b.ID, kind: "merge", desc: cmd, msgIdx: i})
					}
				}

				if nameIsGitPR(b.Name) && inputObj != nil {
					action, _ := inputObj["action"].(string)
					switch strings.ToLower(action) {
					case "checks", "watch":
						st.prCalls = append(st.prCalls, prCallState{id: b.ID, kind: "checks", desc: "git_pr checks", msgIdx: i})
					case "merge":
						st.prCalls = append(st.prCalls, prCallState{id: b.ID, kind: "merge", desc: "git_pr merge", msgIdx: i})
					}
				}

				if nameIsDelegate(b.Name) {
					st.delegateCalls = append(st.delegateCalls, delegateCallState{id: b.ID, name: b.Name, msgIdx: i})
				}
			} else if afterUser && b.Type == "tool_result" && b.ID != "" {
				for k := len(st.verifyCalls) - 1; k >= 0; k-- {
					if st.verifyCalls[k].id == b.ID {
						st.lastVerifyIdx = st.verifyCalls[k].msgIdx
						st.lastVerifyCmd = st.verifyCalls[k].cmd
						st.lastVerifyFailed = resultIndicatesFailure(extractToolResultText(b), b.IsError)
						break
					}
				}
				for k := len(st.delegateCalls) - 1; k >= 0; k-- {
					if st.delegateCalls[k].id == b.ID {
						st.lastDelegateIdx = st.delegateCalls[k].msgIdx
						st.lastDelegateTool = st.delegateCalls[k].name
						st.lastDelegateFailed = delegateResultIndicatesFailure(extractToolResultText(b), b.IsError)
						break
					}
				}
				for k := len(st.prCalls) - 1; k >= 0; k-- {
					if st.prCalls[k].id == b.ID {
						resText := extractToolResultText(b)
						if st.prCalls[k].kind == "merge" && !b.IsError {
							st.hasPendingPRChecks = false
							st.pendingPRDesc = ""
						} else if st.prCalls[k].kind == "checks" {
							if resultIndicatesPendingPRChecks(resText, b.IsError) {
								st.hasPendingPRChecks = true
								st.pendingPRDesc = st.prCalls[k].desc
							} else {
								st.hasPendingPRChecks = false
								st.pendingPRDesc = ""
							}
						}
						break
					}
				}
			}
		}
	}

	return st
}

func (st *transcriptState) isArmed(maxCont int) bool {
	if maxCont <= 0 || st.completionCallsSinceUser >= maxCont {
		return false
	}
	if st.completionCallsSinceUser >= 1 && st.realToolCallsSinceLastComplete == 0 {
		return false
	}
	return st.hasEditAny || len(st.openTodos) > 0 || st.lastVerifyFailed ||
		st.lastDelegateFailed || st.hasPendingPRChecks || st.userPromptActionable
}

func (st *transcriptState) firstStubFile() *editedFileState {
	for i := range st.editedFiles {
		if st.editedFiles[i].hasStub {
			return &st.editedFiles[i]
		}
	}
	return nil
}

func (st *transcriptState) summary() string {
	var b strings.Builder
	if len(st.editedFiles) > 0 {
		b.WriteString("Edited files: ")
		for i, f := range st.editedFiles {
			if i > 0 {
				b.WriteString(", ")
			}
			b.WriteString(f.path)
		}
		b.WriteByte('\n')
	} else {
		b.WriteString("Edited files: (none observed)\n")
	}
	if st.lastVerifyCmd != "" {
		b.WriteString("Last build/test command: ")
		b.WriteString(st.lastVerifyCmd)
		if st.lastVerifyFailed {
			b.WriteString(" (FAILED)\n")
		} else {
			b.WriteString(" (passed)\n")
		}
	} else {
		b.WriteString("Last build/test command: (none observed)\n")
	}
	if st.lastDelegateTool != "" {
		b.WriteString("Last delegate/review call: ")
		b.WriteString(st.lastDelegateTool)
		if st.lastDelegateFailed {
			b.WriteString(" (FAILED/BLOCKED)\n")
		} else {
			b.WriteString(" (completed)\n")
		}
	}
	return b.String()
}

func (st *transcriptState) buildPolicy(judgeGaps string) string {
	if st.completionCallsAny == 0 || !strings.HasPrefix(st.lastCompletionID, completionCallPrefix) {
		return ""
	}
	tag := st.lastCompletionID[len(completionCallPrefix):]
	var b strings.Builder
	switch {
	case strings.HasPrefix(tag, "todos_") && len(st.openTodos) > 0:
		b.WriteString("<aimee-completion-policy>Your preceding response attempted to stop while " +
			"unfinished todo items remain open:\n")
		for _, item := range st.openTodos {
			b.WriteString("- ")
			b.WriteString(item)
			b.WriteByte('\n')
		}
		b.WriteString("Complete every remaining item using your tools, update the todo statuses to " +
			"completed, and verify your changes before responding. Do not stop early or " +
			"defer remaining work to the user.</aimee-completion-policy>")
	case strings.HasPrefix(tag, "test_") && st.lastVerifyCmd != "":
		b.WriteString("<aimee-completion-policy>Your preceding response attempted to stop after a " +
			"failing build/test command (`")
		b.WriteString(st.lastVerifyCmd)
		b.WriteString("`) that has not yet passed. Diagnose and fix the failure now, then re-run " +
			"verification until it passes cleanly before responding.</aimee-completion-policy>")
	case strings.HasPrefix(tag, "delegate_"):
		b.WriteString("<aimee-completion-policy>Your preceding response attempted to stop after a " +
			"delegated subtask or review (`")
		if st.lastDelegateTool != "" {
			b.WriteString(st.lastDelegateTool)
		} else {
			b.WriteString("delegate")
		}
		b.WriteString("`) failed or returned blocking findings that have not yet been resolved. " +
			"Review the failure/findings, re-delegate or fix the issues, and verify the result " +
			"before responding.</aimee-completion-policy>")
	case strings.HasPrefix(tag, "stub_"):
		b.WriteString("<aimee-completion-policy>Your preceding edit left an incomplete placeholder/TODO stub")
		if sf := st.firstStubFile(); sf != nil {
			b.WriteString(" in `")
			b.WriteString(sf.path)
			b.WriteString("` (`")
			b.WriteString(sf.stubExcerpt)
			b.WriteString("`)")
		}
		b.WriteString(". Replace every stub/placeholder with complete working code and re-run " +
			"verification before responding.</aimee-completion-policy>")
	case strings.HasPrefix(tag, "verify_"):
		b.WriteString("<aimee-completion-policy>Your preceding response attempted to stop after editing " +
			"files without running build/test verification afterward, even though the request " +
			"requires verification. Run the relevant build/test command now and confirm it " +
			"passes before responding.</aimee-completion-policy>")
	case strings.HasPrefix(tag, "wait_"):
		b.WriteString("<aimee-completion-policy>Your preceding response tried to stop and go idle " +
			"while waiting on an in-progress PR, CI checks, build, or delegate task")
		if st.pendingPRDesc != "" {
			b.WriteString(" (`")
			b.WriteString(st.pendingPRDesc)
			b.WriteString("`)")
		}
		b.WriteString(". Do not end your turn with a text-only reply while checks or jobs are " +
			"still pending; an idle turn will sit unattended instead of finishing the work. " +
			"Hand the PR to Aimee (`aimee git pr watch number=<N> auto=true`) so Aimee " +
			"monitors CI, runs an attribution-verified merge when green, and wakes you on merge " +
			"or failure — or actively poll (`aimee git pr checks` / `aimee git pr failures`) and " +
			"continue non-overlapping work until complete.</aimee-completion-policy>")
	case strings.HasPrefix(tag, "punt_"):
		b.WriteString("<aimee-completion-policy>Your preceding response announced unexecuted next steps " +
			"or deferred remaining implementation/verification to the user instead of " +
			"completing it. Use the available tools now to execute every remaining step and " +
			"verify the result before responding. Do not summarize a plan or partial progress " +
			"as done.</aimee-completion-policy>")
	case strings.HasPrefix(tag, "judge_"):
		b.WriteString("<aimee-completion-policy>An independent completion check against the user's " +
			"original request found unfinished work:\n")
		if judgeGaps != "" {
			b.WriteString(judgeGaps)
		} else {
			b.WriteString("Requested deliverables appear incomplete or unverified.")
		}
		b.WriteString("\nUse the available tools now to finish every missing item and verify the " +
			"complete result before responding.</aimee-completion-policy>")
	default:
		return completionPolicySiblings
	}
	return b.String()
}

// EvaluateCompletion executes the armed/policy/evaluate completion-gate
// operations on a canonical IR transcript.
func EvaluateCompletion(req CompletionRequest) (CompletionResponse, bool) {
	if req.Version != 1 {
		return CompletionResponse{}, false
	}
	resp := CompletionResponse{Version: 1}
	st := analyzeTranscript(req.Messages)

	switch req.Op {
	case "armed":
		resp.Armed = st.isArmed(req.MaxContinuations)
		return resp, true
	case "policy":
		resp.Policy = st.buildPolicy(req.JudgeGaps)
		return resp, true
	case "evaluate":
		resp.Armed = st.isArmed(req.MaxContinuations)
		if !resp.Armed || textDeclaresBlocker(req.ResponseText) {
			return resp, true
		}
		switch {
		case st.hasEditAny && responseConfirmsRelatedDefect(req.ResponseText) && responseDefersRepair(req.ResponseText):
			resp.ReasonTag = "siblings"
		case len(st.openTodos) > 0:
			resp.ReasonTag = "todos"
		case st.lastVerifyFailed:
			resp.ReasonTag = "test"
		case st.lastDelegateFailed && st.lastEditIdx <= st.lastDelegateIdx:
			resp.ReasonTag = "delegate"
		case st.firstStubFile() != nil:
			resp.ReasonTag = "stub"
		case st.hasEditSinceUser && st.userRequestsVerification && st.lastVerifyIdx < st.lastEditIdx:
			resp.ReasonTag = "verify"
		case !st.lastToolWasBackground && (st.hasPendingPRChecks || responseIsPassiveWait(req.ResponseText)):
			resp.ReasonTag = "wait"
		case responseIsPrematurePunt(req.ResponseText, st.userPromptActionable && !st.hasEditSinceUser):
			resp.ReasonTag = "punt"
		case st.userPromptActionable && st.completionCallsSinceUser == 0:
			resp.NeedsJudge = true
			resp.UserPrompt = st.userPrompt
			resp.TranscriptSummary = st.summary()
		}
		return resp, true
	default:
		return CompletionResponse{}, false
	}
}
