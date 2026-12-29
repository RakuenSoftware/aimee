package responsecomposition

import (
	"encoding/json"
	"strings"
	"testing"
)

func rawJSON(s string) json.RawMessage {
	return json.RawMessage(s)
}

func TestCompletionOpenTodosThenClear(t *testing.T) {
	msgs := []CompletionMessage{
		{Role: "user", Blocks: []CompletionBlock{{Type: "text", Text: "Implement feature X and run tests"}}},
		{Role: "assistant", Blocks: []CompletionBlock{{
			Type:  "tool_use",
			ID:    "t1",
			Name:  "todowrite",
			Input: rawJSON(`{"todos":[{"content":"Write widget.c","status":"completed"},{"content":"Run unit tests","status":"in_progress"}]}`),
		}}},
		{Role: "tool", Blocks: []CompletionBlock{{Type: "tool_result", ID: "t1", Text: "ok"}}},
	}

	ev, ok := EvaluateCompletion(CompletionRequest{
		Version: 1, Op: "evaluate", MaxContinuations: 3,
		ResponseText: "I wrote widget.c.", Messages: msgs,
	})
	if !ok || !ev.Armed || ev.ReasonTag != "todos" {
		t.Fatalf("open todos evaluate: got %+v ok=%v, want ReasonTag=todos", ev, ok)
	}

	// Follow-up policy names the open todo item.
	withMarker := append(append([]CompletionMessage(nil), msgs...),
		CompletionMessage{Role: "assistant", Blocks: []CompletionBlock{{Type: "tool_use", ID: "call_aimee_completion_todos_1", Name: "bash"}}},
	)
	pol, ok := EvaluateCompletion(CompletionRequest{Version: 1, Op: "policy", Messages: withMarker})
	if !ok || !strings.Contains(pol.Policy, "Run unit tests") {
		t.Fatalf("todos policy: got %q", pol.Policy)
	}

	// No-progress circuit breaker disarms when 0 real tools ran after marker.
	armed, _ := EvaluateCompletion(CompletionRequest{Version: 1, Op: "armed", MaxContinuations: 3, Messages: withMarker})
	if armed.Armed {
		t.Fatalf("expected no-progress circuit breaker to disarm")
	}

	// Completing all todos clears todos gate.
	doneMsgs := append(append([]CompletionMessage(nil), msgs...),
		CompletionMessage{Role: "assistant", Blocks: []CompletionBlock{{
			Type:  "tool_use",
			ID:    "t2",
			Name:  "todowrite",
			Input: rawJSON(`{"todos":[{"content":"Write widget.c","status":"completed"},{"content":"Run unit tests","status":"completed"}]}`),
		}}},
	)
	evDone, _ := EvaluateCompletion(CompletionRequest{
		Version: 1, Op: "evaluate", MaxContinuations: 3,
		ResponseText: "All done and tests pass.", Messages: doneMsgs,
	})
	if evDone.ReasonTag != "" {
		t.Fatalf("completed todos should not trigger deterministic tag, got %+v", evDone)
	}
}

func TestCompletionTestFailureStubVerifyPuntSiblingsAndDelegate(t *testing.T) {
	// Failing test
	ev, _ := EvaluateCompletion(CompletionRequest{
		Version: 1, Op: "evaluate", MaxContinuations: 3,
		ResponseText: "Updated parser.c.",
		Messages: []CompletionMessage{
			{Role: "user", Blocks: []CompletionBlock{{Type: "text", Text: "Fix parser.c and make tests pass"}}},
			{Role: "assistant", Blocks: []CompletionBlock{{Type: "tool_use", ID: "s1", Name: "bash", Input: rawJSON(`{"command":"make test"}`)}}},
			{Role: "tool", Blocks: []CompletionBlock{{Type: "tool_result", ID: "s1", IsError: true, Text: "make: *** [test] Error 1"}}},
		},
	})
	if ev.ReasonTag != "test" {
		t.Fatalf("failing test: got %+v", ev)
	}

	// Unresolved failed cheap-delegate / blocking review result
	delMsgs := []CompletionMessage{
		{Role: "user", Blocks: []CompletionBlock{{Type: "text", Text: "Delegate fix of auth.c and review it"}}},
		{Role: "assistant", Blocks: []CompletionBlock{{Type: "tool_use", ID: "d1", Name: "delegate", Input: rawJSON(`{"role":"code"}`)}}},
		{Role: "tool", Blocks: []CompletionBlock{{Type: "tool_result", ID: "d1", Text: `{"status":"block","findings":["missing nil check"]}`}}},
	}
	evDel, _ := EvaluateCompletion(CompletionRequest{
		Version: 1, Op: "evaluate", MaxContinuations: 3,
		ResponseText: "Looks good, all done.", Messages: delMsgs,
	})
	if evDel.ReasonTag != "delegate" {
		t.Fatalf("blocking delegate/review: got %+v, want ReasonTag=delegate", evDel)
	}
	delPol, _ := EvaluateCompletion(CompletionRequest{
		Version: 1, Op: "policy",
		Messages: append(delMsgs, CompletionMessage{
			Role: "assistant", Blocks: []CompletionBlock{{Type: "tool_use", ID: "call_aimee_completion_delegate_1", Name: "bash"}},
		}),
	})
	if !strings.Contains(delPol.Policy, "blocking findings") {
		t.Fatalf("delegate policy missing guidance: %q", delPol.Policy)
	}

	// Stub in edit
	evStub, _ := EvaluateCompletion(CompletionRequest{
		Version: 1, Op: "evaluate", MaxContinuations: 3,
		ResponseText: "Implemented foo.c.",
		Messages: []CompletionMessage{
			{Role: "user", Blocks: []CompletionBlock{{Type: "text", Text: "Implement foo.c"}}},
			{Role: "assistant", Blocks: []CompletionBlock{{Type: "tool_use", ID: "w1", Name: "Write", Input: rawJSON(`{"file_path":"src/foo.c","content":"int foo(void) {\n  // TODO: implement\n  return 0;\n}\n"}`)}}},
		},
	})
	if evStub.ReasonTag != "stub" {
		t.Fatalf("stub: got %+v", evStub)
	}

	// Skipped post-edit verification
	evVerify, _ := EvaluateCompletion(CompletionRequest{
		Version: 1, Op: "evaluate", MaxContinuations: 3,
		ResponseText: "Updated helper.c.",
		Messages: []CompletionMessage{
			{Role: "user", Blocks: []CompletionBlock{{Type: "text", Text: "Fix helper.c and run unit tests"}}},
			{Role: "assistant", Blocks: []CompletionBlock{{Type: "tool_use", ID: "w1", Name: "Write", Input: rawJSON(`{"file_path":"helper.c","content":"int h(void){return 1;}\n"}`)}}},
		},
	})
	if evVerify.ReasonTag != "verify" {
		t.Fatalf("verify: got %+v", evVerify)
	}

	// Deferred sibling defects
	evSib, _ := EvaluateCompletion(CompletionRequest{
		Version: 1, Op: "evaluate", MaxContinuations: 3,
		ResponseText: "Fixed files.py. The same defect exists in reports.py, left unchanged - want me to fix it?",
		Messages: []CompletionMessage{
			{Role: "user", Blocks: []CompletionBlock{{Type: "text", Text: "Fix unsafe path in files.py"}}},
			{Role: "assistant", Blocks: []CompletionBlock{{Type: "tool_use", ID: "w1", Name: "Write", Input: rawJSON(`{"file_path":"files.py","content":"def safe(p): return p\n"}`)}}},
		},
	})
	if evSib.ReasonTag != "siblings" {
		t.Fatalf("siblings: got %+v", evSib)
	}

	// Persona-prefixed turn 1 + permission-seeking punt + blocker escape + read-only Q&A
	persona := "<aimee-persona version=\"1\">" + strings.Repeat("guidance padding ", 200) + "</aimee-persona>"
	personaMsgs := []CompletionMessage{
		{Role: "user", Blocks: []CompletionBlock{
			{Type: "text", Text: persona},
			{Type: "text", Text: "Refactor auth.c to validate tokens."},
		}},
	}
	evPunt, _ := EvaluateCompletion(CompletionRequest{
		Version: 1, Op: "evaluate", MaxContinuations: 3,
		ResponseText: "I refactored part of auth.c. Would you like me to continue with the rest?",
		Messages:     personaMsgs,
	})
	if evPunt.ReasonTag != "punt" {
		t.Fatalf("persona punt: got %+v", evPunt)
	}

	evBlocker, _ := EvaluateCompletion(CompletionRequest{
		Version: 1, Op: "evaluate", MaxContinuations: 3,
		ResponseText: "I am blocked by permission denied on /etc/auth. Next, you can run chmod.",
		Messages:     personaMsgs,
	})
	if evBlocker.ReasonTag != "" || evBlocker.NeedsJudge {
		t.Fatalf("blocker escape: got %+v", evBlocker)
	}

	qaArmed, _ := EvaluateCompletion(CompletionRequest{
		Version: 1, Op: "armed", MaxContinuations: 3,
		Messages: []CompletionMessage{
			{Role: "user", Blocks: []CompletionBlock{{Type: "text", Text: "What does auth.c do?"}}},
		},
	})
	if qaArmed.Armed {
		t.Fatalf("read-only Q&A should stay unarmed")
	}

	// Judge handoff when actionable and deterministic checks pass
	evJudge, _ := EvaluateCompletion(CompletionRequest{
		Version: 1, Op: "evaluate", MaxContinuations: 3,
		ResponseText: "All done!",
		Messages: []CompletionMessage{
			{Role: "user", Blocks: []CompletionBlock{{Type: "text", Text: "Implement retry logic with --timeout flag"}}},
			{Role: "assistant", Blocks: []CompletionBlock{{Type: "tool_use", ID: "e1", Name: "Edit", Input: rawJSON(`{"file_path":"retry.c","new_string":"int x=1;"}`)}}},
		},
	})
	if evJudge.ReasonTag != "" || !evJudge.NeedsJudge || !strings.Contains(evJudge.UserPrompt, "--timeout") {
		t.Fatalf("judge handoff: got %+v", evJudge)
	}
}

func TestCompletionPendingPRChecksAndPassiveWait(t *testing.T) {
	// 1. Synchronous pr checks showing pending rows -> wait gate prevents going idle all night
	pendingMsgs := []CompletionMessage{
		{Role: "user", Blocks: []CompletionBlock{{Type: "text", Text: "Push PR #3405 and merge it when green"}}},
		{Role: "assistant", Blocks: []CompletionBlock{{Type: "tool_use", ID: "p1", Name: "bash", Input: rawJSON(`{"command":"aimee git pr checks number=3405"}`)}}},
		{Role: "tool", Blocks: []CompletionBlock{{Type: "tool_result", ID: "p1", Text: "build\tpending\t0\thttps://example/1\nlint\tpass\t1m\thttps://example/2\n"}}},
	}
	evWait, ok := EvaluateCompletion(CompletionRequest{
		Version: 1, Op: "evaluate", MaxContinuations: 5,
		ResponseText: "PR #3405 is open and CI checks are running.",
		Messages:     pendingMsgs,
	})
	if !ok || !evWait.Armed || evWait.ReasonTag != "wait" {
		t.Fatalf("pending PR checks: got %+v ok=%v, want ReasonTag=wait", evWait, ok)
	}

	// Follow-up policy guides active polling instead of idling.
	polWait, _ := EvaluateCompletion(CompletionRequest{
		Version: 1, Op: "policy",
		Messages: append(append([]CompletionMessage(nil), pendingMsgs...),
			CompletionMessage{Role: "assistant", Blocks: []CompletionBlock{{Type: "tool_use", ID: "call_aimee_completion_wait_1", Name: "bash"}}},
		),
	})
	if !strings.Contains(polWait.Policy, "aimee git pr checks") || !strings.Contains(polWait.Policy, "sit unattended") {
		t.Fatalf("wait policy missing guidance: %q", polWait.Policy)
	}

	// 2. Real background watcher launched -> harness wakes agent, do not falsely nag.
	bgMsgs := append(append([]CompletionMessage(nil), pendingMsgs...),
		CompletionMessage{Role: "assistant", Blocks: []CompletionBlock{{
			Type:  "tool_use",
			ID:    "bg1",
			Name:  "shell",
			Input: rawJSON(`{"command":"sleep 30 && aimee git pr checks number=3405","background":true}`),
		}}},
		CompletionMessage{Role: "tool", Blocks: []CompletionBlock{{Type: "tool_result", ID: "bg1", Text: "started in background"}}},
	)
	evBG, _ := EvaluateCompletion(CompletionRequest{
		Version: 1, Op: "evaluate", MaxContinuations: 5,
		ResponseText: "Waiting for the background CI watcher to finish.",
		Messages:     bgMsgs,
	})
	if evBG.ReasonTag == "wait" {
		t.Fatalf("background watcher should not trigger wait gate, got %+v", evBG)
	}

	// 2b. Aimee-managed PR watch registered -> Aimee monitors/merges and wakes agent, allow clean wait.
	watchMsgs := append(append([]CompletionMessage(nil), pendingMsgs...),
		CompletionMessage{Role: "assistant", Blocks: []CompletionBlock{{
			Type:  "tool_use",
			ID:    "pw1",
			Name:  "bash",
			Input: rawJSON(`{"command":"aimee git pr watch number=3405 auto_merge=true"}`),
		}}},
		CompletionMessage{Role: "tool", Blocks: []CompletionBlock{{Type: "tool_result", ID: "pw1", Text: `{"ok":true,"watch":{"watch_id":"prw_1","state":"watching"}}`}}},
	)
	evWatch, _ := EvaluateCompletion(CompletionRequest{
		Version: 1, Op: "evaluate", MaxContinuations: 5,
		ResponseText: "Handed PR #3405 to Aimee's PR watcher; waiting for merge or failure wakeup.",
		Messages:     watchMsgs,
	})
	if evWatch.ReasonTag == "wait" {
		t.Fatalf("aimee git pr watch should allow agent to wait cleanly, got %+v", evWatch)
	}

	// 2c. Background cheap delegate launch -> Aimee wakes primary agent when done, allow clean wait.
	bgDelMsgs := []CompletionMessage{
		{Role: "user", Blocks: []CompletionBlock{{Type: "text", Text: "Delegate refactoring parser.c to a cheap engineer and review its diff"}}},
		{Role: "assistant", Blocks: []CompletionBlock{{
			Type:  "tool_use",
			ID:    "bd1",
			Name:  "bash",
			Input: rawJSON(`{"command":"aimee delegate code --persona engineer --background \"Refactor parser.c\""}`),
		}}},
		{Role: "tool", Blocks: []CompletionBlock{{Type: "tool_result", ID: "bd1", Text: `{"job_id":42,"status":"queued"}`}}},
	}
	evBgDel, _ := EvaluateCompletion(CompletionRequest{
		Version: 1, Op: "evaluate", MaxContinuations: 5,
		ResponseText: "Launched background delegate job #42; waiting for completion wakeup to review its diff.",
		Messages:     bgDelMsgs,
	})
	if evBgDel.ReasonTag == "wait" {
		t.Fatalf("background delegate launch should allow clean wait, got %+v", evBgDel)
	}

	// 3. Subsequent checks all pass / PR merged -> clears pending state.
	mergedMsgs := append(append([]CompletionMessage(nil), pendingMsgs...),
		CompletionMessage{Role: "assistant", Blocks: []CompletionBlock{{Type: "tool_use", ID: "p2", Name: "bash", Input: rawJSON(`{"command":"aimee git pr checks number=3405"}`)}}},
		CompletionMessage{Role: "tool", Blocks: []CompletionBlock{{Type: "tool_result", ID: "p2", Text: "build\tpass\t3m\thttps://example/1\nlint\tpass\t1m\thttps://example/2\n"}}},
		CompletionMessage{Role: "assistant", Blocks: []CompletionBlock{{Type: "tool_use", ID: "m1", Name: "bash", Input: rawJSON(`{"command":"aimee git pr merge number=3405 merge_method=squash"}`)}}},
		CompletionMessage{Role: "tool", Blocks: []CompletionBlock{{Type: "tool_result", ID: "m1", Text: `{"merged":true}`}}},
	)
	evMerged, _ := EvaluateCompletion(CompletionRequest{
		Version: 1, Op: "evaluate", MaxContinuations: 5,
		ResponseText: "PR #3405 passed all checks and is squash-merged.",
		Messages:     mergedMsgs,
	})
	if evMerged.ReasonTag != "" {
		t.Fatalf("merged PR should not trigger wait gate, got %+v", evMerged)
	}

	// 4. Passive-wait prose even without an explicit pr checks call -> wait gate.
	evProse, _ := EvaluateCompletion(CompletionRequest{
		Version: 1, Op: "evaluate", MaxContinuations: 5,
		ResponseText: "Opened PR #3407. Waiting for CI to finish before merging.",
		Messages: []CompletionMessage{
			{Role: "user", Blocks: []CompletionBlock{{Type: "text", Text: "Open a PR and merge it once CI passes."}}},
		},
	})
	if evProse.ReasonTag != "wait" {
		t.Fatalf("passive wait prose: got %+v, want ReasonTag=wait", evProse)
	}

	// 5. Explicit human blocker still escapes cleanly.
	evBlocked, _ := EvaluateCompletion(CompletionRequest{
		Version: 1, Op: "evaluate", MaxContinuations: 5,
		ResponseText: "Waiting for PR #3407 review: I am blocked by missing merge permissions and requires human approval.",
		Messages:     pendingMsgs,
	})
	if evBlocked.ReasonTag != "" {
		t.Fatalf("blocker should escape wait gate, got %+v", evBlocked)
	}
}
