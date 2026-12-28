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
