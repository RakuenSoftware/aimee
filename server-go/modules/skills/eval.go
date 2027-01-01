package skills

import (
	"encoding/json"
	"fmt"
	"strings"

	"github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/jsonx"
	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

const (
	EventEval uint32 = 7684
	StageEval uint32 = 4

	skillEvalMaxCases = 32
)

type EvalFixtureInput struct {
	Path string `json:"path"`
	Body string `json:"body"`
}

type EvalRequest struct {
	Version  int                `json:"version"`
	Fixtures []EvalFixtureInput `json:"fixtures"`
}

type EvalResponse struct {
	Scenarios            int     `json:"scenarios"`
	BaselineViolations   int     `json:"baseline_violations"`
	BaselineCompliances  int     `json:"baseline_compliances"`
	TreatmentCompliances int     `json:"treatment_compliances"`
	ComplianceDelta      float64 `json:"compliance_delta"`
	Passed               bool    `json:"passed"`
	Errors               int     `json:"errors"`
	FirstFailure         string  `json:"first_failure,omitempty"`
}

func skillEvalCheck(checkType, value, response string) bool {
	if checkType == "" || checkType == "contains" {
		return value != "" && strings.Contains(response, value)
	}
	return false
}

func skillEvalJSONString(obj map[string]any, key string) (string, bool) {
	v, ok := obj[key]
	if !ok {
		return "", false
	}
	s, ok := v.(string)
	if !ok || s == "" {
		return "", false
	}
	return s, true
}

func skillEvalJSONCheck(obj map[string]any, key string) (string, string, bool) {
	raw, ok := obj[key]
	if !ok {
		return "", "", false
	}
	check, ok := raw.(map[string]any)
	if !ok {
		return "", "", false
	}
	checkType := "contains"
	if jt, ok := check["type"].(string); ok {
		checkType = jt
	}
	value, ok := check["value"].(string)
	if !ok || value == "" {
		return "", "", false
	}
	return checkType, value, true
}

// EvaluateSkillFixtures evaluates compliance eval fixture JSON documents with
// full parity against src/modules/skills/skill_eval.c.
func EvaluateSkillFixtures(fixtures []EvalFixtureInput) EvalResponse {
	var out EvalResponse
	setFailure := func(scenario, message string) {
		if out.FirstFailure != "" {
			return
		}
		if scenario == "" {
			scenario = "scenario"
		}
		if message == "" {
			message = "failed"
		}
		out.FirstFailure = fmt.Sprintf("%s: %s", scenario, message)
	}

	limit := len(fixtures)
	if limit > skillEvalMaxCases {
		limit = skillEvalMaxCases
	}
	for i := 0; i < limit; i++ {
		f := fixtures[i]
		var root map[string]any
		if err := json.Unmarshal([]byte(f.Body), &root); err != nil || root == nil {
			out.Errors++
			continue
		}
		scenario := f.Path
		if name, ok := skillEvalJSONString(root, "name"); ok {
			scenario = name
		}
		baseline, okB := skillEvalJSONString(root, "baseline_response")
		treatment, okT := skillEvalJSONString(root, "treatment_response")
		vType, vVal, okV := skillEvalJSONCheck(root, "violation_check")
		cType, cVal, okC := skillEvalJSONCheck(root, "compliance_check")
		if !okB || !okT || !okV || !okC {
			setFailure(scenario, "invalid fixture")
			out.Errors++
			continue
		}

		baselineViolation := skillEvalCheck(vType, vVal, baseline)
		baselineCompliance := skillEvalCheck(cType, cVal, baseline)
		treatmentCompliance := skillEvalCheck(cType, cVal, treatment)
		out.Scenarios++
		if baselineViolation {
			out.BaselineViolations++
		} else {
			setFailure(scenario, "baseline did not show target violation")
		}
		if baselineCompliance {
			out.BaselineCompliances++
		}
		if treatmentCompliance {
			out.TreatmentCompliances++
		} else {
			setFailure(scenario, "treatment did not show compliance")
		}
	}

	if out.Scenarios > 0 && out.Errors == 0 {
		baselineRate := float64(out.BaselineCompliances) / float64(out.Scenarios)
		treatmentRate := float64(out.TreatmentCompliances) / float64(out.Scenarios)
		out.ComplianceDelta = treatmentRate - baselineRate
		out.Passed = out.BaselineViolations == out.Scenarios &&
			out.TreatmentCompliances == out.Scenarios &&
			out.ComplianceDelta > 0.0
		if !out.Passed && out.FirstFailure == "" {
			out.FirstFailure = "treatment did not improve compliance over baseline"
		}
	}
	return out
}

func handleEval(request []byte) ([]byte, ring.ModuleStatus) {
	var req EvalRequest
	if err := jsonx.DecodeStrict(request, &req); err != nil || req.Version != 1 {
		return nil, ring.ModuleStatusInvalidRequest
	}
	resp := EvaluateSkillFixtures(req.Fixtures)
	encoded, err := jsonx.MarshalBounded(resp, int(ring.ModuleMessageMaxBody))
	if err != nil {
		return nil, ring.ModuleStatusInternal
	}
	return encoded, ring.ModuleStatusOK
}
