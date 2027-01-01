package responsecomposition

import (
	"bytes"
	"encoding/json"
	"os"
	"path/filepath"
	"slices"
	"strings"
	"testing"
	"time"
)

type corpusFile struct {
	SchemaVersion int `json:"schema_version"`
	Cases         []struct {
		ID             string `json:"id"`
		ExpectCollapse bool   `json:"expect_collapse"`
		Kind           string `json:"kind"`
		Text           string `json:"text"`
	} `json:"cases"`
}

func TestRepetitionCollapseCheckedInCorpusPrecision(t *testing.T) {
	raw, err := os.ReadFile(filepath.Join("testdata", "repetition_collapse_corpus.json"))
	if err != nil {
		t.Fatalf("read corpus: %v", err)
	}
	var corpus corpusFile
	if err := json.Unmarshal(raw, &corpus); err != nil {
		t.Fatalf("unmarshal corpus: %v", err)
	}
	if len(corpus.Cases) < 8 {
		t.Fatalf("expected >= 8 corpus cases, got %d", len(corpus.Cases))
	}

	cfg := DefaultCollapseConfig()
	cfg.Enabled = true
	cfg.Mode = ModeObserve

	tp, fp, fn := 0, 0, 0
	for _, tc := range corpus.Cases {
		det, err := NewCollapseDetector(cfg)
		if err != nil {
			t.Fatal(err)
		}
		fired := false
		// Stream in small chunks (17 bytes) to exercise streaming ring buffer.
		data := []byte(tc.Text)
		for off := 0; off < len(data); off += 17 {
			end := off + 17
			if end > len(data) {
				end = len(data)
			}
			if sig := det.Feed(data[off:end]); sig.Fired {
				fired = true
				break
			}
		}
		if tc.ExpectCollapse && fired {
			tp++
		} else if !tc.ExpectCollapse && fired {
			fp++
			t.Errorf("false positive on legitimate repeat case %q (%s)", tc.ID, tc.Kind)
		} else if tc.ExpectCollapse && !fired {
			fn++
			t.Errorf("false negative on collapse case %q (%s)", tc.ID, tc.Kind)
		}
	}
	if tp == 0 || fn > 0 {
		t.Fatalf("expected all collapse cases detected: tp=%d fn=%d fp=%d", tp, fn, fp)
	}
	precision := float64(tp) / float64(tp+fp)
	if precision < 0.98 {
		t.Fatalf("corpus precision %.4f < required 0.98 (tp=%d fp=%d)", precision, tp, fp)
	}
}

func TestSemanticRungIsScaffoldedAndDisabledByDefault(t *testing.T) {
	cfg := DefaultCollapseConfig()
	if cfg.EnableSemanticRung {
		t.Fatal("semantic rung must be disabled by default")
	}
	// Near-verbatim repeat differing only in punctuation/casing/whitespace.
	stream := "Intro sentence. " +
		"Wait let me reconsider the exact step boundary in detail now! " +
		"wait,  let me reconsider the exact step boundary in detail now? " +
		"Wait   let me reconsider the exact step boundary in detail now. " +
		"WAIT: let me reconsider the exact step boundary in detail now! "

	detDefault, err := NewCollapseDetector(cfg)
	if err != nil {
		t.Fatal(err)
	}
	if sig := detDefault.Feed([]byte(stream)); sig.Fired {
		t.Fatalf("default verbatim-only detector should not fire semantic rung: %+v", sig)
	}

	cfg.EnableSemanticRung = true
	detSem, err := NewCollapseDetector(cfg)
	if err != nil {
		t.Fatal(err)
	}
	sig := detSem.Feed([]byte(stream))
	if !sig.Fired || sig.Rung != "semantic" {
		t.Fatalf("expected semantic rung scaffold to fire when explicitly enabled, got %+v", sig)
	}
}

func TestGuardrailObserveModeForwardsByteForByteIdentical(t *testing.T) {
	cfg := DefaultCollapseConfig()
	cfg.Enabled = true
	cfg.Mode = ModeObserve
	cfg.HoldbackBytes = 256

	g, err := NewCollapseGuardrail(cfg, 0.2, 2048)
	if err != nil {
		t.Fatal(err)
	}

	loop := "Wait, let me reconsider this boundary condition carefully and check again. "
	full := []byte("Coherent opening sentence. " + strings.Repeat(loop, 8))
	var out bytes.Buffer
	observed := false
	maxPostTokens := 0
	for off := 0; off < len(full); off += 23 {
		end := off + 23
		if end > len(full) {
			end = len(full)
		}
		dir := g.Step(BlockText, full[off:end])
		if dir.Stop {
			t.Fatal("observe mode must never stop the stream")
		}
		if dir.Action == "observe" {
			observed = true
		}
		if dir.PostDetectionTok > maxPostTokens {
			maxPostTokens = dir.PostDetectionTok
		}
		out.Write(dir.Emit)
	}
	out.Write(g.Finish())

	if !bytes.Equal(out.Bytes(), full) {
		t.Fatalf("observe mode mutated stream output (got %d bytes, want %d bytes)", out.Len(), len(full))
	}
	if !observed || maxPostTokens <= 0 {
		t.Fatalf("observe mode failed to record collapse and counterfactual tokens (observed=%v postTokens=%d)", observed, maxPostTokens)
	}
}

func TestGuardrailTruncateInsideOlderAndNoBoundaryAndPinnedStopReasons(t *testing.T) {
	// Pinned stop-reason table (§2).
	if m := PinnedStopReason(BlockText, true); m.Anthropic != "max_tokens" || m.OpenAI != "length" || m.Detail != StopDetailValue {
		t.Fatalf("unexpected visible text stop mapping: %+v", m)
	}
	if m := PinnedStopReason(BlockThinking, true); m.Anthropic != "end_turn" || m.OpenAI != "stop" || m.Detail != StopDetailValue {
		t.Fatalf("unexpected post-text thinking stop mapping: %+v", m)
	}
	if m := PinnedStopReason(BlockThinking, false); m.Anthropic != "max_tokens" || m.OpenAI != "length" || m.Detail != StopDetailValue {
		t.Fatalf("unexpected pre-text thinking stop mapping: %+v", m)
	}

	// Case 1: Loop-start inside holdback — coherent prefix preserved, looping tail cut.
	cfg := DefaultCollapseConfig()
	cfg.Enabled = true
	cfg.Mode = ModeTruncate
	cfg.HoldbackBytes = 600
	g, err := NewCollapseGuardrail(cfg, 0.1, 2048)
	if err != nil {
		t.Fatal(err)
	}
	prefix := "The root cause is an unclosed file descriptor in the worker pool. "
	loop := "Wait, let me reconsider whether the worker pool leaked the descriptor here. "
	synthetic := []byte(prefix + strings.Repeat(loop, 12))
	var emitted bytes.Buffer
	var finalDir Directive
	for off := 0; off < len(synthetic); off += 31 {
		end := off + 31
		if end > len(synthetic) {
			end = len(synthetic)
		}
		dir := g.Step(BlockText, synthetic[off:end])
		emitted.Write(dir.Emit)
		if dir.Stop {
			finalDir = dir
			break
		}
	}
	if !finalDir.Stop || finalDir.StopReason == nil || finalDir.StopReason.Anthropic != "max_tokens" {
		t.Fatalf("expected truncate stop with pinned max_tokens reason, got %+v", finalDir)
	}
	if !strings.HasPrefix(emitted.String(), strings.TrimSpace(prefix)) {
		t.Fatalf("coherent prefix was not preserved: %q", emitted.String())
	}
	if emitted.Len() >= len(synthetic)/2 {
		t.Fatalf("truncate did not substantially reduce served bytes: emitted=%d total=%d", emitted.Len(), len(synthetic))
	}

	// Case 2: Loop-start older than holdback (tiny holdback) — stops future deltas cleanly.
	cfg2 := DefaultCollapseConfig()
	cfg2.Enabled = true
	cfg2.Mode = ModeTruncate
	cfg2.HoldbackBytes = 64
	g2, _ := NewCollapseGuardrail(cfg2, 0.1, 2048)
	var emitted2 bytes.Buffer
	stopped := false
	for off := 0; off < len(synthetic); off += 29 {
		end := off + 29
		if end > len(synthetic) {
			end = len(synthetic)
		}
		dir := g2.Step(BlockThinking, synthetic[off:end])
		emitted2.Write(dir.Emit)
		if dir.Stop {
			stopped = true
			if dir.StopReason == nil || dir.StopReason.Anthropic != "max_tokens" {
				t.Fatalf("thinking before visible text must map to max_tokens, got %+v", dir.StopReason)
			}
			break
		}
	}
	if !stopped || emitted2.Len() >= len(synthetic) {
		t.Fatalf("older-than-holdback case failed to stop early: stopped=%v emitted=%d total=%d", stopped, emitted2.Len(), len(synthetic))
	}

	// Case 3: No sentence boundary in range — flushes nothing further and closes immediately.
	if b := LastSentenceBoundary([]byte("no punctuation at all here"), 20); b != 0 {
		t.Fatalf("expected 0 when no sentence boundary in range, got %d", b)
	}

	// Case 4: Fail-open flush releases held-back bytes unchanged.
	gOpen, _ := NewCollapseGuardrail(cfg, 0.2, 1024)
	_ = gOpen.Step(BlockText, []byte("Held back text waiting for flush."))
	flushed := gOpen.FailOpenFlush()
	if string(flushed) != "Held back text waiting for flush." {
		t.Fatalf("FailOpenFlush lost held-back bytes: %q", string(flushed))
	}
}

func TestGuardrailResampleBoundedAndFallsThroughToTruncate(t *testing.T) {
	cfg := DefaultCollapseConfig()
	cfg.Enabled = true
	cfg.Mode = ModeResample
	cfg.ResampleEnabled = true
	cfg.ResampleMaxRetries = 2
	cfg.ResampleExtraCap = 300
	cfg.HoldbackBytes = 300

	g, err := NewCollapseGuardrail(cfg, 0.2, 400)
	if err != nil {
		t.Fatal(err)
	}
	loop := strings.Repeat("Wait, let me double check this exact intermediate equation step again. ", 5)

	d1 := g.Step(BlockText, []byte("First coherent line. "+loop))
	if d1.Action != "resample" || d1.Resample == nil || d1.Resample.Attempt != 1 {
		t.Fatalf("expected first resample attempt, got %+v", d1)
	}
	if d1.Resample.Temperature <= 0.2 || d1.Resample.StopSequence == "" || d1.Resample.MaxTokens > 300 {
		t.Fatalf("invalid resample params: %+v", d1.Resample)
	}

	// Extra cap (300) was consumed by attempt 1 -> next collapse must fall through to truncate.
	d2 := g.Step(BlockText, []byte(loop))
	if d2.Action != "truncate" || !d2.Stop {
		t.Fatalf("expected budget-capped fallthrough to truncate, got %+v", d2)
	}
}

func TestCollapseCalibrationAndPromotionGates(t *testing.T) {
	var cal CollapseCalibrator
	stratum := CalibrationStratumKey{BackendID: "local-qwen", PromptClass: "reasoning", ContextBucket: "4k-16k"}

	// Low temp (0.1): 4/5 collapse in observe mode.
	for i := 0; i < 5; i++ {
		cal.Record(CollapseEvent{
			BackendID:            stratum.BackendID,
			ModelID:              "qwen-reasoning",
			RequestedTemperature: 0.1,
			PromptClass:          stratum.PromptClass,
			ContextBucket:        stratum.ContextBucket,
			Collapsed:            i < 4,
			ModeActed:            ModeObserve,
			PreventedTailTokens:  200,
		})
	}
	// Warmer temp (0.6): 1/5 collapse in observe mode.
	for i := 0; i < 5; i++ {
		cal.Record(CollapseEvent{
			BackendID:            stratum.BackendID,
			ModelID:              "qwen-reasoning",
			RequestedTemperature: 0.6,
			PromptClass:          stratum.PromptClass,
			ContextBucket:        stratum.ContextBucket,
			Collapsed:            i == 0,
			ModeActed:            ModeObserve,
			PreventedTailTokens:  40,
		})
	}
	// Acting-mode estimated event at temp 0.9 must NOT contaminate observe-mode calibration.
	for i := 0; i < 10; i++ {
		cal.Record(CollapseEvent{
			BackendID:              stratum.BackendID,
			ModelID:                "qwen-reasoning",
			RequestedTemperature:   0.9,
			PromptClass:            stratum.PromptClass,
			ContextBucket:          stratum.ContextBucket,
			Collapsed:              false,
			ModeActed:              ModeTruncate,
			PreventedTailEstimated: true,
		})
	}

	rec, ok := cal.RecommendTemperature(stratum, 5)
	if !ok {
		t.Fatal("expected temperature recommendation")
	}
	if rec.RecommendedTemperature != 0.6 || rec.AutoApply {
		t.Fatalf("unexpected recommendation (must pick 0.6 observe-only and AutoApply=false): %+v", rec)
	}
	if len(cal.Metrics()) != 1 {
		t.Fatalf("expected 1 stratum metric row, got %d", len(cal.Metrics()))
	}

	// §4 Shadow & Canary promotion gates.
	if err := EvaluateShadowGate(ShadowGateInput{CorpusPrecision: 0.99, LivePrecisionLowerCI: 0.96, CounterfactualTokensSave: 500, PerDeltaP99MS: 0.15, LatencyBudgetMS: 1.0}); err != nil {
		t.Fatalf("valid shadow gate failed: %v", err)
	}
	if err := EvaluateShadowGate(ShadowGateInput{CorpusPrecision: 0.95, LivePrecisionLowerCI: 0.96, CounterfactualTokensSave: 500, PerDeltaP99MS: 0.15, LatencyBudgetMS: 1.0}); err == nil {
		t.Fatal("shadow gate must fail when corpus precision < 0.98")
	}
	if err := EvaluateCanaryGate(CanaryGateInput{ActedTurns: 250, WindowDays: 5, LivePrecisionLowerCI: 0.96, CoherentPrefixPreservation: 0.995, ConfirmedFalseTruncations: 0}); err != nil {
		t.Fatalf("valid canary gate failed: %v", err)
	}
	if err := EvaluateCanaryGate(CanaryGateInput{ActedTurns: 150, WindowDays: 5, LivePrecisionLowerCI: 0.96, CoherentPrefixPreservation: 0.995, ConfirmedFalseTruncations: 0}); err == nil {
		t.Fatal("canary gate must fail with < 200 acted turns")
	}
	if err := EvaluateCanaryGate(CanaryGateInput{ActedTurns: 250, WindowDays: 5, LivePrecisionLowerCI: 0.96, CoherentPrefixPreservation: 0.995, ConfirmedFalseTruncations: 1}); err == nil {
		t.Fatal("canary gate must fail on any confirmed false truncation")
	}
}

func TestCollapseDetectorPerDeltaLatencyBudget(t *testing.T) {
	cfg := DefaultCollapseConfig()
	cfg.Enabled = true
	cfg.Mode = ModeObserve
	det, err := NewCollapseDetector(cfg)
	if err != nil {
		t.Fatal(err)
	}
	// Fill the full window with non-repeating realistic text (worst case).
	seed := make([]byte, cfg.WindowBytes)
	for i := range seed {
		seed[i] = byte('a' + (i*31+i/7)%26)
	}
	det.Feed(seed)

	delta := []byte("token_chunk_1234 ")
	const samples = 200
	durations := make([]time.Duration, samples)
	for i := 0; i < samples; i++ {
		start := time.Now()
		_ = det.Feed(delta)
		durations[i] = time.Since(start)
	}
	// Verify p99 and median stay within budget without flaking on a single
	// OS scheduler preemption or GC pause on shared CI runners under -race.
	slices.Sort(durations)
	median := durations[samples/2]
	p99 := durations[int(float64(samples)*0.99)-1]
	if median > 2*time.Millisecond {
		t.Fatalf("per-delta median latency too high: %v", median)
	}
	if p99 > 5*time.Millisecond {
		t.Fatalf("per-delta p99 latency too high: %v", p99)
	}
}

func BenchmarkCollapseDetectorPerDelta(b *testing.B) {
	cfg := DefaultCollapseConfig()
	cfg.Enabled = true
	cfg.Mode = ModeObserve
	det, err := NewCollapseDetector(cfg)
	if err != nil {
		b.Fatal(err)
	}
	seed := make([]byte, cfg.WindowBytes)
	for i := range seed {
		seed[i] = byte('a' + (i*37+i/11)%26)
	}
	det.Feed(seed)
	delta := []byte("next reasoning token ")

	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		_ = det.Feed(delta)
	}
}
