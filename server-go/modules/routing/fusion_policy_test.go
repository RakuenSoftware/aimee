package routing

import (
	"errors"
	"testing"
)

func TestFusionPolicyAuthorizationAndHealthFallback(t *testing.T) {
	policy := ScopeFusionPolicy{
		ScopeID:             "proj:payments",
		Surface:             SearchSurfaceKB,
		DefaultMode:         FusionModeRRF,
		AllowedModes:        []FusionMode{FusionModeRRF, FusionModeFacet, FusionModeLexical},
		AllowCallerOverride: true,
		RequireOperatorRole: true,
	}
	healthy := FusionBackendHealth{VectorHealthy: true, LexicalHealthy: true, FacetHealthy: true}
	evidence := []FusionBenchmarkEvidence{
		{Mode: FusionModeRRF, BenchmarkID: "bench-2027-01", NDCGAt10: 0.78, RecallAt10: 0.85, P95LatencyMs: 35, SampleCount: 100},
		{Mode: FusionModeFacet, BenchmarkID: "bench-2027-01", NDCGAt10: 0.84, RecallAt10: 0.89, P95LatencyMs: 41, SampleCount: 100},
		{Mode: FusionModeVector, BenchmarkID: "tiny-pilot", NDCGAt10: 0.99, RecallAt10: 0.99, P95LatencyMs: 12, SampleCount: 5}, // underpowered -> ignored
	}

	// Non-operator cannot override when RequireOperatorRole is true.
	if _, err := ResolveFusionSelection(policy, FusionModeFacet, false, healthy, evidence); !errors.Is(err, ErrFusionOverrideForbidden) {
		t.Fatalf("expected ErrFusionOverrideForbidden, got %v", err)
	}

	// Operator can override to allowed mode; recommendation is attached but not auto-applied.
	res, err := ResolveFusionSelection(policy, FusionModeRRF, true, healthy, evidence)
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	if res.RequestedFusionMode != FusionModeRRF || res.EffectiveFusionMode != FusionModeRRF || res.FallbackReason != "" {
		t.Fatalf("unexpected resolution: %+v", res)
	}
	if res.Recommendation == nil || res.Recommendation.RecommendedMode != FusionModeFacet || res.Recommendation.AutoApplied {
		t.Fatalf("expected observe-only facet recommendation, got %+v", res.Recommendation)
	}

	// Disallowed mode fails closed even for operator.
	if _, err := ResolveFusionSelection(policy, FusionModeWeighted, true, healthy, evidence); !errors.Is(err, ErrFusionModeNotAllowed) {
		t.Fatalf("expected ErrFusionModeNotAllowed, got %v", err)
	}

	// Degraded vector backend triggers transparent fallback to lexical with fallback_reason.
	degraded := FusionBackendHealth{VectorHealthy: false, LexicalHealthy: true, FacetHealthy: true}
	fb, err := ResolveFusionSelection(policy, FusionModeRRF, true, degraded, evidence)
	if err != nil {
		t.Fatalf("fallback resolution errored: %v", err)
	}
	if fb.RequestedFusionMode != FusionModeRRF || fb.EffectiveFusionMode != FusionModeLexical || fb.FallbackReason != "vector_backend_degraded" {
		t.Fatalf("unexpected degraded fallback: %+v", fb)
	}
}

func TestFusionCodeSearchParityAndSurfaceIsolation(t *testing.T) {
	kbPol := DefaultScopeFusionPolicy("proj:core", SearchSurfaceKB)
	codePol := DefaultScopeFusionPolicy("proj:core", SearchSurfaceCode)
	healthy := FusionBackendHealth{VectorHealthy: true, LexicalHealthy: true, SymbolHealthy: true}

	// code_hybrid is rejected on KB surface.
	if _, err := ResolveFusionSelection(kbPol, FusionModeCodeHybrid, true, healthy, nil); !errors.Is(err, ErrFusionModeNotAllowed) {
		t.Fatalf("expected code_hybrid rejected on KB surface, got %v", err)
	}

	// code_hybrid succeeds on code surface and falls back cleanly when symbol index degrades.
	res, err := ResolveFusionSelection(codePol, "", false, healthy, nil)
	if err != nil || res.EffectiveFusionMode != FusionModeCodeHybrid {
		t.Fatalf("expected default code_hybrid, got %+v err=%v", res, err)
	}
	noSym := FusionBackendHealth{VectorHealthy: true, LexicalHealthy: true, SymbolHealthy: false}
	resNoSym, err := ResolveFusionSelection(codePol, FusionModeCodeHybrid, false, noSym, nil)
	if err != nil || resNoSym.EffectiveFusionMode != FusionModeRRF || resNoSym.FallbackReason != "code_symbol_index_degraded" {
		t.Fatalf("unexpected code fallback: %+v err=%v", resNoSym, err)
	}
}
