package learning

import (
	"encoding/json"
	"math"
	"testing"

	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

func TestComputeAttributionPairedAndThreshold(t *testing.T) {
	cells := []AblationCell{
		// Baseline ("full")
		{TaskName: "t1", Ablation: "full", Passed: 1, Total: 1},
		{TaskName: "t2", Ablation: "full", Passed: 1, Total: 1},
		{TaskName: "t3", Ablation: "full", Passed: 2, Total: 2},
		{TaskName: "t4", Ablation: "full", Passed: 0, Total: 1},
		// Arm with >= 3 paired tasks (attributable)
		{TaskName: "t1", Ablation: "no_memory", Passed: 0, Total: 1},
		{TaskName: "t2", Ablation: "no_memory", Passed: 1, Total: 1},
		{TaskName: "t3", Ablation: "no_memory", Passed: 1, Total: 2},
		// Arm with only 2 paired tasks (not attributable -> delta stays 0)
		{TaskName: "t1", Ablation: "no_tools", Passed: 0, Total: 1},
		{TaskName: "t2", Ablation: "no_tools", Passed: 0, Total: 1},
		// Unpaired arm (still returned, attributable=false)
		{TaskName: "unmatched", Ablation: "no_skills", Passed: 1, Total: 1},
	}

	got := ComputeAttribution(cells, 8)
	if len(got) != 3 {
		t.Fatalf("len(got) = %d, want 3: %+v", len(got), got)
	}

	// no_memory: base_sum = 3.0, arm_sum = 1.5, paired = 3 -> delta = 0.5
	if got[0].Ablation != "no_memory" || got[0].TasksCompared != 3 || !got[0].Attributable ||
		got[0].BaselinePassed != 3 || got[0].ArmPassed != 2 || math.Abs(got[0].Delta-0.5) > 1e-9 {
		t.Fatalf("got[0] = %+v, want no_memory paired=3 delta=0.5 attributable=true", got[0])
	}

	// no_tools: paired=2 < 3 -> attributable=false, delta=0
	if got[1].Ablation != "no_tools" || got[1].TasksCompared != 2 || got[1].Attributable || got[1].Delta != 0 {
		t.Fatalf("got[1] = %+v, want no_tools paired=2 attributable=false delta=0", got[1])
	}

	// no_skills: paired=0 -> attributable=false
	if got[2].Ablation != "no_skills" || got[2].TasksCompared != 0 || got[2].Attributable {
		t.Fatalf("got[2] = %+v, want no_skills paired=0 attributable=false", got[2])
	}
}

func TestHandleAttributionWire(t *testing.T) {
	reqBytes, err := json.Marshal(AttributionRequest{
		Version: 1,
		Max:     4,
		Cells: []AblationCell{
			{TaskName: "t1", Ablation: "full", Passed: 1, Total: 1},
			{TaskName: "t2", Ablation: "full", Passed: 1, Total: 1},
			{TaskName: "t3", Ablation: "full", Passed: 1, Total: 1},
			{TaskName: "t1", Ablation: "no_rerank", Passed: 0, Total: 1},
			{TaskName: "t2", Ablation: "no_rerank", Passed: 0, Total: 1},
			{TaskName: "t3", Ablation: "no_rerank", Passed: 1, Total: 1},
		},
	})
	if err != nil {
		t.Fatal(err)
	}

	respBytes, status := Handle(ring.ModuleInvocation{StageID: StageAttribution}, reqBytes)
	if status != ring.ModuleStatusOK {
		t.Fatalf("Handle status = %v, want OK", status)
	}
	var resp AttributionResponse
	if err := json.Unmarshal(respBytes, &resp); err != nil {
		t.Fatalf("unmarshal response: %v", err)
	}
	if resp.Version != 1 || len(resp.Arms) != 1 || !resp.Arms[0].Attributable || math.Abs(resp.Arms[0].Delta-(2.0/3.0)) > 1e-9 {
		t.Fatalf("unexpected response: %+v", resp)
	}

	if _, status := Handle(ring.ModuleInvocation{StageID: StageAttribution}, []byte(`{"version":2}`)); status != ring.ModuleStatusInvalidRequest {
		t.Fatalf("bad version status = %v, want InvalidRequest", status)
	}
	if _, status := Handle(ring.ModuleInvocation{StageID: StageAttribution, DeadlineNS: 1}, reqBytes); status != ring.ModuleStatusCancelled {
		t.Fatalf("cancelled status = %v, want Cancelled", status)
	}
}
