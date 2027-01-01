package routing

import (
	"errors"
	"fmt"
	"strings"
)

// FusionMode identifies a retrieval ranking fusion strategy across KB document
// and code-search surfaces.
type FusionMode string

const (
	FusionModeRRF        FusionMode = "rrf"
	FusionModeWeighted   FusionMode = "weighted"
	FusionModeFacet      FusionMode = "facet"
	FusionModeLexical    FusionMode = "lexical"
	FusionModeVector     FusionMode = "vector"
	FusionModeCodeHybrid FusionMode = "code_hybrid"
)

// SearchSurface distinguishes KB document search from code-intelligence search.
type SearchSurface string

const (
	SearchSurfaceKB   SearchSurface = "kb"
	SearchSurfaceCode SearchSurface = "code"
)

// ScopeFusionPolicy governs which fusion modes may be selected and who may
// override the default within a tenant/project scope.
type ScopeFusionPolicy struct {
	ScopeID             string        `json:"scope_id"`
	Surface             SearchSurface `json:"surface"`
	DefaultMode         FusionMode    `json:"default_mode"`
	AllowedModes        []FusionMode  `json:"allowed_modes"`
	AllowCallerOverride bool          `json:"allow_caller_override"`
	RequireOperatorRole bool          `json:"require_operator_role"`
}

// FusionBackendHealth describes live retrieval backend availability.
type FusionBackendHealth struct {
	VectorHealthy  bool   `json:"vector_healthy"`
	LexicalHealthy bool   `json:"lexical_healthy"`
	FacetHealthy   bool   `json:"facet_healthy"`
	SymbolHealthy  bool   `json:"symbol_healthy"`
	Reason         string `json:"reason,omitempty"`
}

// FusionBenchmarkEvidence backs recommendations with measured offline/live
// retrieval metrics rather than silent heuristics.
type FusionBenchmarkEvidence struct {
	Mode         FusionMode `json:"mode"`
	BenchmarkID  string     `json:"benchmark_id"`
	NDCGAt10     float64    `json:"ndcg_at_10"`
	RecallAt10   float64    `json:"recall_at_10"`
	P95LatencyMs float64    `json:"p95_latency_ms"`
	SampleCount  int        `json:"sample_count"`
}

// FusionRecommendation is an explicit, evidence-backed suggestion surfaced to
// CLI/web operators instead of silently switching modes.
type FusionRecommendation struct {
	RecommendedMode FusionMode              `json:"recommended_mode"`
	Evidence        FusionBenchmarkEvidence `json:"evidence"`
	Rationale       string                  `json:"rationale"`
	AutoApplied     bool                    `json:"auto_applied"` // always false
}

// FusionResolution is the machine-readable report returned to CLI and web
// callers showing requested mode, effective mode, fallback reason, health, and
// benchmark provenance.
type FusionResolution struct {
	Surface             SearchSurface         `json:"surface"`
	ScopeID             string                `json:"scope_id"`
	RequestedFusionMode FusionMode            `json:"requested_fusion_mode"`
	EffectiveFusionMode FusionMode            `json:"effective_fusion_mode"`
	FallbackReason      string                `json:"fallback_reason,omitempty"`
	Health              FusionBackendHealth   `json:"health"`
	Recommendation      *FusionRecommendation `json:"recommendation,omitempty"`
}

var (
	ErrUnsupportedFusionMode   = errors.New("routing: unsupported fusion mode")
	ErrFusionOverrideForbidden = errors.New("routing: caller is not authorized to override fusion mode for scope")
	ErrFusionModeNotAllowed    = errors.New("routing: fusion mode is not permitted by scope policy")
)

func ValidFusionMode(mode FusionMode) bool {
	switch mode {
	case FusionModeRRF, FusionModeWeighted, FusionModeFacet,
		FusionModeLexical, FusionModeVector, FusionModeCodeHybrid:
		return true
	default:
		return false
	}
}

func modeAllowedInPolicy(policy ScopeFusionPolicy, mode FusionMode) bool {
	if len(policy.AllowedModes) == 0 {
		return mode == policy.DefaultMode
	}
	for _, m := range policy.AllowedModes {
		if m == mode {
			return true
		}
	}
	return false
}

// DefaultScopeFusionPolicy returns safe defaults for KB and code-search surfaces.
func DefaultScopeFusionPolicy(scopeID string, surface SearchSurface) ScopeFusionPolicy {
	if surface == SearchSurfaceCode {
		return ScopeFusionPolicy{
			ScopeID:             scopeID,
			Surface:             SearchSurfaceCode,
			DefaultMode:         FusionModeCodeHybrid,
			AllowedModes:        []FusionMode{FusionModeCodeHybrid, FusionModeRRF, FusionModeLexical, FusionModeVector},
			AllowCallerOverride: true,
		}
	}
	return ScopeFusionPolicy{
		ScopeID:             scopeID,
		Surface:             SearchSurfaceKB,
		DefaultMode:         FusionModeRRF,
		AllowedModes:        []FusionMode{FusionModeRRF, FusionModeWeighted, FusionModeFacet, FusionModeLexical, FusionModeVector},
		AllowCallerOverride: true,
	}
}

// RecommendFusionMode picks the highest-NDCG mode with adequate sample support
// (>=30 queries) and returns an observe-only recommendation (never auto-applied).
func RecommendFusionMode(evidence []FusionBenchmarkEvidence) *FusionRecommendation {
	var best *FusionBenchmarkEvidence
	for i := range evidence {
		ev := &evidence[i]
		if !ValidFusionMode(ev.Mode) || ev.SampleCount < 30 {
			continue
		}
		if best == nil || ev.NDCGAt10 > best.NDCGAt10 ||
			(ev.NDCGAt10 == best.NDCGAt10 && ev.P95LatencyMs < best.P95LatencyMs) {
			best = ev
		}
	}
	if best == nil {
		return nil
	}
	return &FusionRecommendation{
		RecommendedMode: best.Mode,
		Evidence:        *best,
		Rationale: fmt.Sprintf("benchmark %s (n=%d): NDCG@10=%.4f, Recall@10=%.4f, p95=%.1fms",
			best.BenchmarkID, best.SampleCount, best.NDCGAt10, best.RecallAt10, best.P95LatencyMs),
		AutoApplied: false,
	}
}

// ResolveFusionSelection validates per-scope override authorization, applies
// health-aware fallbacks, and reports requested vs effective mode plus
// evidence-backed recommendations without silently mutating operator intent.
func ResolveFusionSelection(
	policy ScopeFusionPolicy,
	requested FusionMode,
	callerIsOperator bool,
	health FusionBackendHealth,
	evidence []FusionBenchmarkEvidence,
) (FusionResolution, error) {
	reqMode := FusionMode(strings.ToLower(strings.TrimSpace(string(requested))))
	if reqMode == "" {
		reqMode = policy.DefaultMode
	}
	if !ValidFusionMode(reqMode) {
		return FusionResolution{}, fmt.Errorf("%w: %q", ErrUnsupportedFusionMode, reqMode)
	}
	if reqMode == FusionModeCodeHybrid && policy.Surface != SearchSurfaceCode {
		return FusionResolution{}, fmt.Errorf("%w: %q is only valid on code surface", ErrFusionModeNotAllowed, reqMode)
	}

	isOverride := reqMode != policy.DefaultMode
	if isOverride {
		if !policy.AllowCallerOverride {
			return FusionResolution{}, ErrFusionOverrideForbidden
		}
		if policy.RequireOperatorRole && !callerIsOperator {
			return FusionResolution{}, ErrFusionOverrideForbidden
		}
		if !modeAllowedInPolicy(policy, reqMode) {
			return FusionResolution{}, fmt.Errorf("%w: %s", ErrFusionModeNotAllowed, reqMode)
		}
	}

	effective := reqMode
	fallbackReason := ""

	switch reqMode {
	case FusionModeVector:
		if !health.VectorHealthy {
			if health.LexicalHealthy {
				effective = FusionModeLexical
				fallbackReason = "vector_backend_degraded"
			} else {
				fallbackReason = "all_retrieval_backends_degraded"
			}
		}
	case FusionModeRRF, FusionModeWeighted:
		if !health.VectorHealthy && health.LexicalHealthy {
			effective = FusionModeLexical
			fallbackReason = "vector_backend_degraded"
		} else if !health.LexicalHealthy && health.VectorHealthy {
			effective = FusionModeVector
			fallbackReason = "lexical_backend_degraded"
		}
	case FusionModeFacet:
		if !health.FacetHealthy {
			if health.VectorHealthy && health.LexicalHealthy {
				effective = FusionModeRRF
				fallbackReason = "facet_index_unavailable"
			} else if health.LexicalHealthy {
				effective = FusionModeLexical
				fallbackReason = "facet_and_vector_unavailable"
			}
		}
	case FusionModeCodeHybrid:
		if !health.VectorHealthy && health.SymbolHealthy && health.LexicalHealthy {
			effective = FusionModeLexical
			fallbackReason = "code_vector_backend_degraded"
		} else if !health.SymbolHealthy && health.VectorHealthy && health.LexicalHealthy {
			effective = FusionModeRRF
			fallbackReason = "code_symbol_index_degraded"
		}
	}

	return FusionResolution{
		Surface:             policy.Surface,
		ScopeID:             policy.ScopeID,
		RequestedFusionMode: reqMode,
		EffectiveFusionMode: effective,
		FallbackReason:      fallbackReason,
		Health:              health,
		Recommendation:      RecommendFusionMode(evidence),
	}, nil
}
