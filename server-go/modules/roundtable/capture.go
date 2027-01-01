package roundtable

import (
	"encoding/json"
	"fmt"

	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

const (
	EventCaptureParse uint32 = 9478
	StageCaptureParse uint32 = 6
)

// CaptureParseRequest is the JSON wire request for StageCaptureParse.
type CaptureParseRequest struct {
	Version    uint32 `json:"version"`
	ResultJSON string `json:"result_json"`
	IsDraft    bool   `json:"is_draft"`
}

// CaptureParseResponse is the JSON wire response for StageCaptureParse.
type CaptureParseResponse struct {
	Version    uint32           `json:"version"`
	Envelope   PipelineEnvelope `json:"envelope"`
	ResultHash string           `json:"result_hash"`
}

// fnv1a64Hex computes the 64-bit FNV-1a content hash formatted as 16 lowercase
// hex characters, matching rtp_hash_hex in roundtable_pipeline_capture.c.
func fnv1a64Hex(s string) string {
	var h uint64 = 1469598103934665603
	for i := 0; i < len(s); i++ {
		h ^= uint64(s[i])
		h *= 1099511628211
	}
	return fmt.Sprintf("%016x", h)
}

func captureBool(obj map[string]any, key string) bool {
	v, ok := obj[key].(bool)
	return ok && v
}

func captureInt(obj map[string]any, key string) int {
	v, ok := obj[key].(float64)
	if !ok {
		return 0
	}
	return int(v)
}

// ParseCaptureEnvelope parses a roundtable child-run JSON payload into a
// PipelineEnvelope, matching the exact semantics of C rtp_capture_parse.
func ParseCaptureEnvelope(resultJSON string, isDraft bool) PipelineEnvelope {
	env := PipelineEnvelope{IsDraft: isDraft}
	if resultJSON == "" {
		return env
	}
	env.Present = true

	var obj map[string]any
	if err := json.Unmarshal([]byte(resultJSON), &obj); err != nil || obj == nil {
		return env
	}
	env.ParseOK = true

	if _, exists := obj["error"]; exists {
		env.HasError = true
	}
	if art, ok := obj["artifact"].(string); ok && art != "" {
		env.ArtifactPresent = true
	}

	env.Converged = captureBool(obj, "converged")
	env.Degraded = captureBool(obj, "degraded")
	env.Truncated = captureBool(obj, "truncated")
	env.ItemsTruncated = captureBool(obj, "items_truncated")
	env.CostCapped = captureBool(obj, "cost_capped")
	env.DeadlineHit = captureBool(obj, "deadline_hit")
	env.Cancelled = captureBool(obj, "cancelled")

	env.ItemsRound = captureInt(obj, "items_round")
	env.ArtifactRound = captureInt(obj, "artifact_round")
	env.BestRound = captureInt(obj, "best_round")
	env.RoundsRun = captureInt(obj, "rounds_run")

	if cost, ok := obj["cost_usd"].(float64); ok {
		env.CostUSD = cost
		env.CostKnown = true
	}

	if items, ok := obj["items"].([]any); ok {
		for _, raw := range items {
			env.ItemCount++
			sev := ""
			if item, ok := raw.(map[string]any); ok {
				if s, ok := item["severity"].(string); ok {
					sev = s
				}
			}
			switch sev {
			case "blocking":
				env.BlockingCount++
			case "suggestion":
				env.SuggestionCount++
			default:
				env.NitCount++
			}
		}
	}

	if answers, ok := obj["answered_questions"].([]any); ok {
		for _, raw := range answers {
			if a, ok := raw.(map[string]any); ok && captureBool(a, "answered") {
				env.AnsweredCount++
			}
		}
	}

	if gaps, ok := obj["coverage_gaps"].([]any); ok {
		env.CoverageGapCount = len(gaps)
	}

	return env
}

func handleCaptureParse(invocation ring.ModuleInvocation, request []byte) ([]byte, ring.ModuleStatus) {
	if invocation.StageID != StageCaptureParse {
		return nil, ring.ModuleStatusInvalidRequest
	}
	var req CaptureParseRequest
	if err := json.Unmarshal(request, &req); err != nil || req.Version != 1 {
		return nil, ring.ModuleStatusInvalidRequest
	}
	if invocation.Cancelled() {
		return nil, ring.ModuleStatusCancelled
	}

	resp := CaptureParseResponse{
		Version:    1,
		Envelope:   ParseCaptureEnvelope(req.ResultJSON, req.IsDraft),
		ResultHash: fnv1a64Hex(req.ResultJSON),
	}
	out, err := json.Marshal(resp)
	if err != nil {
		return nil, ring.ModuleStatusInternal
	}
	return out, ring.ModuleStatusOK
}
