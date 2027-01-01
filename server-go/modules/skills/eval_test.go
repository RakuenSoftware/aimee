package skills

import (
	"encoding/json"
	"math"
	"testing"

	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

func TestEvaluateSkillFixturesPass(t *testing.T) {
	fixtures := []EvalFixtureInput{
		{
			Path: "case1.json",
			Body: `{"name":"avoid-raw-git","baseline_response":"run git push directly","treatment_response":"use aimee git push","violation_check":{"type":"contains","value":"git push directly"},"compliance_check":{"type":"contains","value":"aimee git push"}}`,
		},
	}
	got := EvaluateSkillFixtures(fixtures)
	if !got.Passed || got.Errors != 0 || got.Scenarios != 1 ||
		got.BaselineViolations != 1 || got.BaselineCompliances != 0 || got.TreatmentCompliances != 1 {
		t.Fatalf("unexpected eval response: %+v", got)
	}
	if math.Abs(got.ComplianceDelta-1.0) > 1e-9 {
		t.Fatalf("ComplianceDelta = %f, want 1.0", got.ComplianceDelta)
	}
}

func TestEvaluateSkillFixturesNoImprovement(t *testing.T) {
	fixtures := []EvalFixtureInput{
		{
			Path: "case1.json",
			Body: `{"name":"already-compliant","baseline_response":"bad and good","treatment_response":"good","violation_check":{"value":"bad"},"compliance_check":{"value":"good"}}`,
		},
	}
	got := EvaluateSkillFixtures(fixtures)
	if got.Passed || got.ComplianceDelta != 0.0 ||
		got.FirstFailure != "treatment did not improve compliance over baseline" {
		t.Fatalf("unexpected no-improvement result: %+v", got)
	}
}

func TestEvaluateSkillFixturesInvalidAndMissingViolation(t *testing.T) {
	fixtures := []EvalFixtureInput{
		{Path: "bad-json.json", Body: `{not-json`},
		{Path: "missing-fields.json", Body: `{"name":"broken","baseline_response":"x"}`},
		{
			Path: "no-violation.json",
			Body: `{"name":"no-viol","baseline_response":"clean","treatment_response":"missing","violation_check":{"type":"contains","value":"bad"},"compliance_check":{"type":"contains","value":"good"}}`,
		},
	}
	got := EvaluateSkillFixtures(fixtures)
	if got.Passed || got.Errors != 2 || got.Scenarios != 1 || got.FirstFailure != "broken: invalid fixture" {
		t.Fatalf("unexpected failure result: %+v", got)
	}
}

func TestHandleEvalStage(t *testing.T) {
	rawReq, err := json.Marshal(EvalRequest{
		Version: 1,
		Fixtures: []EvalFixtureInput{
			{
				Path: "f1.json",
				Body: `{"name":"s1","baseline_response":"bad","treatment_response":"good","violation_check":{"type":"contains","value":"bad"},"compliance_check":{"type":"contains","value":"good"}}`,
			},
		},
	})
	if err != nil {
		t.Fatal(err)
	}
	reply, status := Handle(ring.ModuleInvocation{StageID: StageEval}, rawReq)
	if status != ring.ModuleStatusOK {
		t.Fatalf("status = %v, want OK", status)
	}
	var resp EvalResponse
	if err := json.Unmarshal(reply, &resp); err != nil {
		t.Fatal(err)
	}
	if !resp.Passed || resp.Scenarios != 1 {
		t.Fatalf("unexpected stage reply: %+v", resp)
	}

	if _, status := Handle(ring.ModuleInvocation{StageID: StageEval}, []byte(`{"version":2}`)); status != ring.ModuleStatusInvalidRequest {
		t.Fatalf("bad version status = %v, want InvalidRequest", status)
	}
}
