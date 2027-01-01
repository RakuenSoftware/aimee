package responsecomposition

import (
	"fmt"
	"math"
	"sort"
)

// CollapseEvent is the compact, content-free audit and observability record
// emitted for every served turn when repetition-collapse instrumentation is active.
type CollapseEvent struct {
	BackendID              string        `json:"backend_id"`
	ModelID                string        `json:"model_id"`
	RegistrationID         string        `json:"registration_id,omitempty"`
	RequestedTemperature   float64       `json:"requested_temperature"`
	PromptClass            string        `json:"prompt_class"`
	ContextBucket          string        `json:"context_bucket"`
	Collapsed              bool          `json:"collapsed"`
	BlockKind              BlockKind     `json:"block_kind,omitempty"`
	Severity               float64       `json:"severity,omitempty"`
	ModeActed              GuardrailMode `json:"mode_acted"`
	DroppedHoldbackTokens  int           `json:"dropped_holdback_tokens"`
	PreventedTailTokens    int           `json:"prevented_tail_tokens"`
	PreventedTailEstimated bool          `json:"prevented_tail_estimated"`
}

// CounterfactualTokensSaved returns exact dropped holdback tokens plus the
// observed (in observe mode) or estimated (in acting mode) prevented looping tail.
func (e CollapseEvent) CounterfactualTokensSaved() int {
	return e.DroppedHoldbackTokens + e.PreventedTailTokens
}

// CalibrationStratumKey stratifies collapse rates by backend, prompt class, and
// context length bucket so traffic mix never confounds temperature fits.
type CalibrationStratumKey struct {
	BackendID     string `json:"backend_id"`
	PromptClass   string `json:"prompt_class"`
	ContextBucket string `json:"context_bucket"`
}

// TemperatureRecommendation is a gated serving-temperature recommendation.
// AutoApply is always false; adoption follows the shadow -> canary -> default ladder.
type TemperatureRecommendation struct {
	Stratum                  CalibrationStratumKey `json:"stratum"`
	RecommendedTemperature   float64               `json:"recommended_temperature"`
	ObservedCollapseRate     float64               `json:"observed_collapse_rate"`
	BaselineCollapseRate     float64               `json:"baseline_collapse_rate"`
	ObserveSamples           int                   `json:"observe_samples"`
	EstimatedTokensSavedMean float64               `json:"estimated_tokens_saved_mean"`
	AutoApply                bool                  `json:"auto_apply"`
}

// CollapseCalibrator aggregates content-free CollapseEvents and fits
// per-backend temperature recommendations strictly from observe-mode events.
type CollapseCalibrator struct {
	events []CollapseEvent
}

// Record adds a content-free CollapseEvent to the calibrator.
func (c *CollapseCalibrator) Record(ev CollapseEvent) {
	c.events = append(c.events, ev)
}

// StratumMetrics summarizes collapse rate and tokens saved for one stratum.
type StratumMetrics struct {
	Stratum      CalibrationStratumKey `json:"stratum"`
	Turns        int                   `json:"turns"`
	Collapses    int                   `json:"collapses"`
	CollapseRate float64               `json:"collapse_rate"`
	TokensSaved  int                   `json:"tokens_saved"`
}

// Metrics returns per-stratum collapse rates and tokens saved across all events.
func (c *CollapseCalibrator) Metrics() []StratumMetrics {
	agg := map[CalibrationStratumKey]*StratumMetrics{}
	for _, ev := range c.events {
		key := CalibrationStratumKey{
			BackendID:     ev.BackendID,
			PromptClass:   ev.PromptClass,
			ContextBucket: ev.ContextBucket,
		}
		m := agg[key]
		if m == nil {
			m = &StratumMetrics{Stratum: key}
			agg[key] = m
		}
		m.Turns++
		if ev.Collapsed {
			m.Collapses++
		}
		m.TokensSaved += ev.CounterfactualTokensSaved()
	}
	out := make([]StratumMetrics, 0, len(agg))
	for _, m := range agg {
		if m.Turns > 0 {
			m.CollapseRate = float64(m.Collapses) / float64(m.Turns)
		}
		out = append(out, *m)
	}
	sort.Slice(out, func(i, j int) bool {
		a, b := out[i].Stratum, out[j].Stratum
		if a.BackendID != b.BackendID {
			return a.BackendID < b.BackendID
		}
		if a.PromptClass != b.PromptClass {
			return a.PromptClass < b.PromptClass
		}
		return a.ContextBucket < b.ContextBucket
	})
	return out
}

// RecommendTemperature fits collapse-rate vs temperature for a stratum using
// ONLY observe-mode measurements (never acting-mode estimates). Requires at
// least minSamplesPerTemp observations at each candidate temperature.
func (c *CollapseCalibrator) RecommendTemperature(stratum CalibrationStratumKey, minSamplesPerTemp int) (TemperatureRecommendation, bool) {
	if minSamplesPerTemp < 1 {
		minSamplesPerTemp = 1
	}
	type bucket struct {
		temp        float64
		turns       int
		collapses   int
		tokensSaved int
	}
	byTemp := map[int]*bucket{}
	for _, ev := range c.events {
		if ev.ModeActed != ModeObserve || ev.PreventedTailEstimated {
			continue
		}
		if ev.BackendID != stratum.BackendID || ev.PromptClass != stratum.PromptClass || ev.ContextBucket != stratum.ContextBucket {
			continue
		}
		// Quantize temperature to 0.05 steps for stable bucketing.
		q := int(math.Round(ev.RequestedTemperature * 20))
		b := byTemp[q]
		if b == nil {
			b = &bucket{temp: float64(q) / 20.0}
			byTemp[q] = b
		}
		b.turns++
		if ev.Collapsed {
			b.collapses++
		}
		b.tokensSaved += ev.CounterfactualTokensSaved()
	}

	candidates := make([]*bucket, 0, len(byTemp))
	for _, b := range byTemp {
		if b.turns >= minSamplesPerTemp {
			candidates = append(candidates, b)
		}
	}
	if len(candidates) == 0 {
		return TemperatureRecommendation{}, false
	}
	sort.Slice(candidates, func(i, j int) bool { return candidates[i].temp < candidates[j].temp })

	// Baseline is the lowest measured temperature bucket.
	baseline := candidates[0]
	baselineRate := float64(baseline.collapses) / float64(baseline.turns)

	// Pick the lowest temperature that minimizes collapse rate (avoid over-warming).
	best := baseline
	bestRate := baselineRate
	totalSamples := 0
	totalSaved := 0
	for _, cand := range candidates {
		totalSamples += cand.turns
		totalSaved += cand.tokensSaved
		rate := float64(cand.collapses) / float64(cand.turns)
		if rate+1e-9 < bestRate {
			best = cand
			bestRate = rate
		}
	}

	return TemperatureRecommendation{
		Stratum:                  stratum,
		RecommendedTemperature:   best.temp,
		ObservedCollapseRate:     bestRate,
		BaselineCollapseRate:     baselineRate,
		ObserveSamples:           totalSamples,
		EstimatedTokensSavedMean: float64(totalSaved) / float64(totalSamples),
		AutoApply:                false,
	}, true
}

// ShadowGateInput holds §4 shadow promotion gate measurements.
type ShadowGateInput struct {
	CorpusPrecision          float64
	LivePrecisionLowerCI     float64
	CounterfactualTokensSave int
	PerDeltaP99MS            float64
	LatencyBudgetMS          float64
}

// EvaluateShadowGate enforces the §4 shadow -> canary numeric thresholds.
func EvaluateShadowGate(in ShadowGateInput) error {
	if in.CorpusPrecision < 0.98 {
		return fmt.Errorf("shadow gate failed: corpus precision %.4f < 0.98", in.CorpusPrecision)
	}
	if in.LivePrecisionLowerCI < 0.95 {
		return fmt.Errorf("shadow gate failed: live precision lower CI %.4f < 0.95", in.LivePrecisionLowerCI)
	}
	if in.CounterfactualTokensSave <= 0 {
		return fmt.Errorf("shadow gate failed: counterfactual tokens saved %d <= 0", in.CounterfactualTokensSave)
	}
	budget := in.LatencyBudgetMS
	if budget <= 0 {
		budget = 1.0
	}
	if in.PerDeltaP99MS > budget {
		return fmt.Errorf("shadow gate failed: per-delta p99 %.4fms > budget %.4fms", in.PerDeltaP99MS, budget)
	}
	return nil
}

// CanaryGateInput holds §4 canary promotion gate measurements.
type CanaryGateInput struct {
	ActedTurns                 int
	WindowDays                 float64
	LivePrecisionLowerCI       float64
	CoherentPrefixPreservation float64
	ConfirmedFalseTruncations  int
}

// EvaluateCanaryGate enforces the §4 canary -> default numeric thresholds:
// min 200 acted turns, capped at 500 turns or 7 days, precision lower CI >= 0.95,
// coherent prefix preservation >= 0.99, and zero confirmed false truncations.
func EvaluateCanaryGate(in CanaryGateInput) error {
	if in.ActedTurns < 200 {
		return fmt.Errorf("canary gate failed: acted turns %d < minimum 200", in.ActedTurns)
	}
	if in.ActedTurns > 500 {
		return fmt.Errorf("canary gate failed: acted turns %d exceeds window cap 500", in.ActedTurns)
	}
	if in.WindowDays > 7.0 {
		return fmt.Errorf("canary gate failed: window %.2f days exceeds cap 7.0", in.WindowDays)
	}
	if in.LivePrecisionLowerCI < 0.95 {
		return fmt.Errorf("canary gate failed: live precision lower CI %.4f < 0.95", in.LivePrecisionLowerCI)
	}
	if in.CoherentPrefixPreservation < 0.99 {
		return fmt.Errorf("canary gate failed: coherent prefix preservation %.4f < 0.99", in.CoherentPrefixPreservation)
	}
	if in.ConfirmedFalseTruncations != 0 {
		return fmt.Errorf("canary gate failed: confirmed false truncations %d != 0", in.ConfirmedFalseTruncations)
	}
	return nil
}
