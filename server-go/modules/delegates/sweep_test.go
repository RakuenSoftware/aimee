package delegates

import (
	"encoding/json"
	"testing"

	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

func TestSweepEvalStage(t *testing.T) {
	reqBytes, _ := json.Marshal(SweepEvalRequest{
		Version: 1,
		Op:      "score",
		Callers: []SweepCallerHit{
			{FilePath: "a.c", Caller: "f1"},
			{FilePath: "b.c", Caller: "f2"},
			{FilePath: "c.c", Caller: "f3"},
		},
		BlastDeps: 1,
	})
	reply, status := Handle(ring.ModuleInvocation{StageID: StageSweepEval}, reqBytes)
	if status != ring.ModuleStatusOK {
		t.Fatalf("status=%v, want OK", status)
	}
	var resp SweepEvalResponse
	if err := json.Unmarshal(reply, &resp); err != nil {
		t.Fatal(err)
	}
	if resp.Rank != "strong" || resp.Edges == nil || resp.Edges.DistinctFiles != 3 {
		t.Fatalf("unexpected score resp: %+v", resp)
	}

	parseReq, _ := json.Marshal(SweepEvalRequest{
		Version: 1,
		Op:      "parse",
		Text:    "```json\n{\"candidates\":[{\"seam_file\":\"src/a.c\",\"seam_symbol\":\"foo\",\"claimed_callers\":4}]}\n```",
		Max:     8,
	})
	parseReply, status := Handle(ring.ModuleInvocation{StageID: StageSweepEval}, parseReq)
	if status != ring.ModuleStatusOK {
		t.Fatalf("parse status=%v, want OK", status)
	}
	var parseResp SweepEvalResponse
	if err := json.Unmarshal(parseReply, &parseResp); err != nil {
		t.Fatal(err)
	}
	if len(parseResp.Candidates) != 1 || parseResp.Candidates[0].SeamSymbol != "foo" {
		t.Fatalf("unexpected parse resp: %+v", parseResp)
	}

	if SweepPathSafe("../escape.c") || SweepPathSafe("/etc/passwd") || !SweepPathSafe("src/server/a.c") {
		t.Fatal("SweepPathSafe check failed")
	}
}
