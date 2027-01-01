package learning

import (
	"encoding/json"

	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

const (
	EventAttribution uint32 = 6149
	StageAttribution uint32 = 5

	attributionBaseline = "full"
	attributionMinTasks = 3
	attributionMaxTasks = 512
	attributionMaxArms  = 8
)

// AblationCell mirrors learning_ablation_cell_t in attribution.h.
type AblationCell struct {
	TaskName string `json:"task_name"`
	Ablation string `json:"ablation"`
	Passed   int    `json:"passed"`
	Total    int    `json:"total"`
}

// AttributionResult mirrors learning_attribution_t in attribution.h.
type AttributionResult struct {
	Ablation       string  `json:"ablation"`
	TasksCompared  int     `json:"tasks_compared"`
	BaselinePassed int     `json:"baseline_passed"`
	ArmPassed      int     `json:"arm_passed"`
	Delta          float64 `json:"delta"`
	Attributable   bool    `json:"attributable"`
}

// AttributionRequest is the JSON wire request for StageAttribution.
type AttributionRequest struct {
	Version uint32         `json:"version"`
	Cells   []AblationCell `json:"cells"`
	Max     int            `json:"max,omitempty"`
}

// AttributionResponse is the JSON wire response for StageAttribution.
type AttributionResponse struct {
	Version uint32              `json:"version"`
	Arms    []AttributionResult `json:"arms"`
}

func ablationCellRate(c AblationCell) float64 {
	if c.Total <= 0 {
		return 0
	}
	return float64(c.Passed) / float64(c.Total)
}

// ComputeAttribution computes paired counterfactual ablation attribution in
// O(n) time by indexing baseline ("full") cells by task name, matching the
// exact semantics and tie-breaking of learning_attribution_compute in C.
func ComputeAttribution(cells []AblationCell, maxArms int) []AttributionResult {
	if maxArms <= 0 {
		maxArms = attributionMaxArms
	}
	// Preserve first-occurrence order of baseline cells and ablated arms,
	// matching find_cell's first-match behavior in C.
	baselineByTask := make(map[string]AblationCell, len(cells))
	armIdx := make(map[string]int, maxArms)
	arms := make([]AttributionResult, 0, maxArms)

	for _, c := range cells {
		if c.Ablation == "" {
			continue
		}
		if c.Ablation == attributionBaseline {
			if _, seen := baselineByTask[c.TaskName]; !seen {
				baselineByTask[c.TaskName] = c
			}
			continue
		}
		if _, exists := armIdx[c.Ablation]; exists || len(arms) >= maxArms {
			continue
		}
		armIdx[c.Ablation] = len(arms)
		arms = append(arms, AttributionResult{Ablation: c.Ablation})
	}

	if len(arms) == 0 {
		return arms
	}

	baseSum := make([]float64, len(arms))
	armSum := make([]float64, len(arms))
	paired := make([]int, len(arms))

	for _, c := range cells {
		idx, ok := armIdx[c.Ablation]
		if !ok || paired[idx] >= attributionMaxTasks || c.Total <= 0 {
			continue
		}
		base, hasBase := baselineByTask[c.TaskName]
		if !hasBase || base.Total <= 0 {
			continue
		}
		baseSum[idx] += ablationCellRate(base)
		armSum[idx] += ablationCellRate(c)
		paired[idx]++
	}

	for i := range arms {
		p := paired[i]
		arms[i].TasksCompared = p
		arms[i].BaselinePassed = int(baseSum[i] + 0.5)
		arms[i].ArmPassed = int(armSum[i] + 0.5)
		if p >= attributionMinTasks {
			arms[i].Delta = (baseSum[i] - armSum[i]) / float64(p)
			arms[i].Attributable = true
		}
	}
	return arms
}

func handleAttribution(request []byte) ([]byte, ring.ModuleStatus) {
	var req AttributionRequest
	if err := json.Unmarshal(request, &req); err != nil || req.Version != 1 {
		return nil, ring.ModuleStatusInvalidRequest
	}
	maxArms := req.Max
	if maxArms < 0 {
		return nil, ring.ModuleStatusInvalidRequest
	}
	resp := AttributionResponse{
		Version: 1,
		Arms:    ComputeAttribution(req.Cells, maxArms),
	}
	out, err := json.Marshal(resp)
	if err != nil {
		return nil, ring.ModuleStatusInternal
	}
	return out, ring.ModuleStatusOK
}
