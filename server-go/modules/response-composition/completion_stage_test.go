package responsecomposition

import (
	"encoding/json"
	"testing"

	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

func TestHandleCompletionStageRoundtrip(t *testing.T) {
	inv := ring.ModuleInvocation{StageID: StageCompletion}
	reqBytes, err := json.Marshal(CompletionRequest{
		Version:          1,
		Op:               "evaluate",
		MaxContinuations: 3,
		ResponseText:     "I inspected auth.c. Next, you can run make test to verify.",
		Messages: []CompletionMessage{
			{Role: "user", Blocks: []CompletionBlock{{Type: "text", Text: "Refactor auth.c to validate tokens."}}},
		},
	})
	if err != nil {
		t.Fatalf("marshal: %v", err)
	}

	raw, status := Handle(inv, reqBytes)
	if status != ring.ModuleStatusOK {
		t.Fatalf("status=%v, want OK", status)
	}
	var resp CompletionResponse
	if err := json.Unmarshal(raw, &resp); err != nil {
		t.Fatalf("unmarshal: %v", err)
	}
	if !resp.Armed || resp.ReasonTag != "punt" {
		t.Fatalf("got %+v, want Armed=true ReasonTag=punt", resp)
	}

	waitReq, err := json.Marshal(CompletionRequest{
		Version:          1,
		Op:               "evaluate",
		MaxContinuations: 5,
		ResponseText:     "PR #3407 is open and CI checks are still pending.",
		Messages: []CompletionMessage{
			{Role: "user", Blocks: []CompletionBlock{{Type: "text", Text: "Push PR #3407 and merge once green."}}},
			{Role: "assistant", Blocks: []CompletionBlock{{Type: "tool_use", ID: "c1", Name: "bash", Input: json.RawMessage(`{"command":"aimee git pr checks number=3407"}`)}}},
			{Role: "tool", Blocks: []CompletionBlock{{Type: "tool_result", ID: "c1", Text: "build\tpending\t0\thttps://example/1\n"}}},
		},
	})
	if err != nil {
		t.Fatalf("marshal wait: %v", err)
	}
	rawWait, status := Handle(inv, waitReq)
	if status != ring.ModuleStatusOK {
		t.Fatalf("wait status=%v, want OK", status)
	}
	var waitResp CompletionResponse
	if err := json.Unmarshal(rawWait, &waitResp); err != nil {
		t.Fatalf("unmarshal wait: %v", err)
	}
	if !waitResp.Armed || waitResp.ReasonTag != "wait" {
		t.Fatalf("got %+v, want Armed=true ReasonTag=wait", waitResp)
	}
}

func TestHandleCompletionStageRejectsInvalidAndCancelled(t *testing.T) {
	inv := ring.ModuleInvocation{StageID: StageCompletion}
	if _, status := Handle(inv, []byte("{bad json")); status != ring.ModuleStatusInvalidRequest {
		t.Fatalf("bad json: got %v, want InvalidRequest", status)
	}
	if _, status := Handle(inv, []byte(`{"version":2,"op":"armed"}`)); status != ring.ModuleStatusInvalidRequest {
		t.Fatalf("bad version: got %v, want InvalidRequest", status)
	}
	if _, status := Handle(inv, []byte(`{"version":1,"op":"unknown"}`)); status != ring.ModuleStatusInvalidRequest {
		t.Fatalf("bad op: got %v, want InvalidRequest", status)
	}
	cancelled := ring.ModuleInvocation{StageID: StageCompletion, DeadlineNS: 1}
	if _, status := Handle(cancelled, []byte(`{"version":1,"op":"armed"}`)); status != ring.ModuleStatusCancelled {
		t.Fatalf("cancelled: got %v, want Cancelled", status)
	}
}
