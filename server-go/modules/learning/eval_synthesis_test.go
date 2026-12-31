package learning

import (
	"encoding/json"
	"strings"
	"testing"

	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

func TestSynthesizeEvalSignatureNormalizationAndDeterminism(t *testing.T) {
	t.Parallel()
	f1 := EvalFailure{
		Origin:      "eval_failure",
		OriginRef:   "run-42",
		Role:        "code",
		Prompt:      "Fix the nil deref in parser",
		FailureMode: "Wrong Exit-Code!",
		CheckType:   "contains",
		CheckValue:  "PASS",
	}
	f2 := f1
	f2.FailureMode = "  wrong   exit   code  "
	f2.CheckValue = "pass"

	r1 := SynthesizeEvalSignature(f1)
	r2 := SynthesizeEvalSignature(f2)
	if !r1.Admissible || !r1.Valid || len(r1.Signature) != 32 {
		t.Fatalf("r1 = %#v", r1)
	}
	if r1.Signature != r2.Signature || r1.TaskName != r2.TaskName {
		t.Fatalf("normalization mismatch: %#v vs %#v", r1, r2)
	}
	if !strings.HasPrefix(r1.TaskName, "regression-") || len(r1.TaskName) != 23 {
		t.Fatalf("task_name = %q", r1.TaskName)
	}
}

func TestEvalSynthesisRejectsMarkupAndControlChars(t *testing.T) {
	t.Parallel()
	bad := []EvalFailure{
		{Prompt: "hello <script>"},
		{Prompt: "ok", FailureMode: "line1\nline2"},
		{Prompt: "ok", Origin: "a|b"},
		{Prompt: "ok", CheckValue: "$HOME"},
		{Prompt: strings.Repeat("a", 513)},
	}
	for i, f := range bad {
		if r := SynthesizeEvalSignature(f); r.Admissible {
			t.Fatalf("case %d: expected inadmissible, got %#v", i, r)
		}
		if r := BuildEvalTaskJSON(f, "regression-1234567890ab"); r.Admissible {
			t.Fatalf("case %d: expected inadmissible task, got %#v", i, r)
		}
	}
}

func TestBuildEvalTaskJSONAndWireContract(t *testing.T) {
	t.Parallel()
	f := EvalFailure{
		Origin:      "correction",
		OriginRef:   "sess-7",
		Prompt:      "Verify error handling on empty input",
		FailureMode: "silent fallback",
		CheckType:   "contains",
		CheckValue:  "invalid input",
	}
	reqBytes, _ := json.Marshal(EvalSynthesisRequest{
		Version:  1,
		Op:       "build_task",
		TaskName: "regression-abcdef012345",
		Failure:  f,
	})
	respBytes, status := Handle(ring.ModuleInvocation{StageID: StageEvalSynthesis}, reqBytes)
	if status != ring.ModuleStatusOK {
		t.Fatalf("status = %v, want OK", status)
	}
	var resp EvalSynthesisResponse
	if err := json.Unmarshal(respBytes, &resp); err != nil {
		t.Fatal(err)
	}
	if !resp.Admissible || !resp.Valid {
		t.Fatalf("resp = %#v", resp)
	}
	if !strings.Contains(resp.TaskJSON, `"role":"execute"`) ||
		!strings.Contains(resp.TaskJSON, `"synthesized":true`) ||
		!strings.Contains(resp.TaskJSON, `"type":"contains"`) {
		t.Fatalf("unexpected task json: %s", resp.TaskJSON)
	}

	// Empty value for contains check is rejected as invalid.
	f.CheckValue = ""
	if r := BuildEvalTaskJSON(f, "regression-abcdef012345"); !r.Admissible || r.Valid {
		t.Fatalf("empty contains value = %#v", r)
	}
	// Unknown op returns InvalidRequest.
	if _, status := Handle(ring.ModuleInvocation{StageID: StageEvalSynthesis}, []byte(`{"version":1,"op":"bogus"}`)); status != ring.ModuleStatusInvalidRequest {
		t.Fatalf("bad op status = %v", status)
	}
}
