package delegates

import (
	"encoding/json"

	"github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/jsonx"
	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

const (
	StageSweepEval uint32 = 26
	EventSweepEval uint32 = 6682 // 4096 + 10*256 + 26
)

type SweepEvalRequest struct {
	Version         int              `json:"version"`
	Op              string           `json:"op"` // "score" | "parse" | "partition" | "path_check"
	Callers         []SweepCallerHit `json:"callers,omitempty"`
	BlastDeps       int              `json:"blast_deps,omitempty"`
	ScoreCfg        *SweepScoreCfg   `json:"score_cfg,omitempty"`
	Text            string           `json:"text,omitempty"`
	Max             int              `json:"max,omitempty"`
	Paths           []string         `json:"paths,omitempty"`
	MaxFilesPerArea int              `json:"max_files_per_area,omitempty"`
	Path            string           `json:"path,omitempty"`
	Globs           []string         `json:"globs,omitempty"`
}

type SweepEvalResponse struct {
	Edges      *SweepEdges      `json:"edges,omitempty"`
	Rank       string           `json:"rank,omitempty"`
	Reason     string           `json:"reason,omitempty"`
	Candidates []SweepCandidate `json:"candidates,omitempty"`
	Areas      []int            `json:"areas,omitempty"`
	AreaCount  int              `json:"area_count,omitempty"`
	Safe       bool             `json:"safe,omitempty"`
	Allowed    bool             `json:"allowed,omitempty"`
}

func handleSweepEval(invocation ring.ModuleInvocation, request []byte) ([]byte, ring.ModuleStatus) {
	if invocation.Cancelled() {
		return nil, ring.ModuleStatusCancelled
	}
	var req SweepEvalRequest
	if err := jsonx.DecodeStrict(request, &req); err != nil || req.Version != 1 {
		return nil, ring.ModuleStatusInvalidRequest
	}
	var resp SweepEvalResponse
	switch req.Op {
	case "score":
		edges := SweepEdgesFromCallers(req.Callers, req.BlastDeps)
		cfg := SweepScoreCfg{MinCallers: 3, MinDistinctFiles: 2, SharedStateTolerance: 1}
		if req.ScoreCfg != nil {
			cfg = *req.ScoreCfg
		}
		rank, reason := SweepScore(edges, cfg)
		resp.Edges = &edges
		resp.Rank = rank
		resp.Reason = reason
	case "parse":
		maxCands := req.Max
		if maxCands <= 0 {
			maxCands = 32
		}
		cands, ok := SweepParseCandidates(req.Text, maxCands)
		if !ok {
			return nil, ring.ModuleStatusInvalidRequest
		}
		resp.Candidates = cands
	case "partition":
		areas, count, ok := SweepPartition(req.Paths, req.MaxFilesPerArea)
		if !ok {
			return nil, ring.ModuleStatusInvalidRequest
		}
		resp.Areas = areas
		resp.AreaCount = count
	case "path_check":
		resp.Safe = SweepPathSafe(req.Path)
		resp.Allowed = resp.Safe && SweepPathAllowed(req.Path, req.Globs)
	default:
		return nil, ring.ModuleStatusInvalidRequest
	}
	out, err := json.Marshal(resp)
	if err != nil {
		return nil, ring.ModuleStatusInternal
	}
	return out, ring.ModuleStatusOK
}
