package benchmarks

import (
	"crypto/sha256"
	"encoding/hex"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func boolPtr(v bool) *bool        { return &v }
func intPtr(v int) *int           { return &v }
func floatPtr(v float64) *float64 { return &v }

func sampleDirectSummary(dataset string, complete bool) DirectSummary {
	h := sha256.Sum256([]byte("fixture-dataset"))
	sha := hex.EncodeToString(h[:])
	maxSamples := 0
	excluded := 0
	if !complete {
		maxSamples = 1
		excluded = 1
	}
	row := DirectCaseRow{
		System:            "aimee",
		Track:             "direct",
		GitCommit:         "deadbeef",
		QuestionID:        "0/q1",
		Verdict:           "CORRECT",
		RetrievalLatencyS: 0.012,
		RetrievedIDs:      []string{"D1:1"},
		Citations:         []string{},
		Answerable:        boolPtr(true),
		RunStatus:         "ok",
	}
	if dataset == "locomo" {
		row.Category = intPtr(1)
	} else {
		row.Subset = "temporal-reasoning"
	}
	RedactPrivateFields(&row)
	return DirectSummary{
		Status:        "ok",
		System:        "aimee",
		Track:         "direct",
		Suite:         dataset,
		Dataset:       dataset,
		DatasetHash:   sha,
		DatasetSHA256: sha,
		GitCommit:     "deadbeef",
		ConfigDigest:  DirectConfigDigest(dataset, 384, "http://embedder.local?token=supersecret"),
		FixturePolicy: "full-text-raw-query-v1",
		Cancelled:     false,
		Cleanup:       CleanupOutcome{OK: true, SessionsClosed: 1},
		Coverage:      MakeCoverage(maxSamples, 0, 1, 1, excluded, 0),
		Metrics: DirectMetricsSummary{
			MRR:             floatPtr(1.0),
			NDCG5:           floatPtr(1.0),
			NDCG10:          floatPtr(1.0),
			Recall5:         floatPtr(1.0),
			Recall10:        floatPtr(1.0),
			Cases:           1,
			OverallAccuracy: 1.0,
		},
		Latency:      DirectLatencySummary{P50MS: 12, P95MS: 12, P99MS: 12, MinMS: 12, MaxMS: 12, Queries: 1},
		LatencyScope: "owner",
		Summary:      map[string]any{"overall_accuracy": 1.0, "cases": 1},
		Results:      []DirectCaseRow{row},
	}
}

func TestValidateBaselineEligibilityRefusesIncompleteOrUncleanRuns(t *testing.T) {
	good := sampleDirectSummary("locomo", true)
	if err := ValidateBaselineEligibility(good); err != nil {
		t.Fatalf("expected complete clean summary to be eligible: %v", err)
	}

	capped := sampleDirectSummary("locomo", false)
	if err := ValidateDirectSummary(capped); err != nil {
		t.Fatalf("capped summary should still be schema-valid: %v", err)
	}
	if err := ValidateBaselineEligibility(capped); err == nil {
		t.Fatal("expected capped summary to be refused for baseline update")
	}

	cancelled := sampleDirectSummary("longmemeval_s", true)
	cancelled.Cancelled = true
	if err := ValidateBaselineEligibility(cancelled); err == nil {
		t.Fatal("expected cancelled run to be refused for baseline update")
	}

	cleanupFailed := sampleDirectSummary("longmemeval_s", true)
	cleanupFailed.Cleanup = CleanupOutcome{OK: false, SessionsClosed: 0, Error: "drop database failed"}
	if err := ValidateBaselineEligibility(cleanupFailed); err == nil {
		t.Fatal("expected failed cleanup run to be refused for baseline update")
	}

	badCaseStatus := sampleDirectSummary("longmemeval_s", true)
	badCaseStatus.Results[0].RunStatus = "timeout"
	if err := ValidateBaselineEligibility(badCaseStatus); err == nil {
		t.Fatal("expected non-ok case run_status to be refused for baseline update")
	}
}

func TestDirectSummaryRedactionAndDeterministicOrdering(t *testing.T) {
	s := sampleDirectSummary("locomo", true)
	s.Results[0].Question = "PRIVATE SECRET QUESTION"
	s.Results[0].GoldAnswer = "PRIVATE SECRET ANSWER"
	if err := ValidateDirectSummary(s); err == nil {
		t.Fatal("unredacted private fields must be rejected")
	}

	RedactPrivateFields(&s.Results[0])
	if err := ValidateDirectSummary(s); err != nil {
		t.Fatalf("redacted summary failed validation: %v", err)
	}

	if strings.Contains(s.ConfigDigest, "supersecret") || len(s.ConfigDigest) != 64 {
		t.Fatalf("config digest leaked secret or has bad length: %q", s.ConfigDigest)
	}

	dup := sampleDirectSummary("locomo", true)
	dup.Results = append(dup.Results, dup.Results[0])
	dup.Coverage.Counts.QuestionsRun = 2
	if err := ValidateDirectSummary(dup); err == nil {
		t.Fatal("duplicate question_id must be rejected")
	}
}

func TestWriteDirectSummaryAndCasesJSONLAtomic(t *testing.T) {
	dir := t.TempDir()
	summaryPath := filepath.Join(dir, "summary.json")
	jsonlPath := filepath.Join(dir, "cases.jsonl")

	s := sampleDirectSummary("longmemeval_s", true)
	if err := WriteDirectSummaryAtomic(summaryPath, s); err != nil {
		t.Fatalf("WriteDirectSummaryAtomic: %v", err)
	}
	if err := WriteCasesJSONLAtomic(jsonlPath, s.Results); err != nil {
		t.Fatalf("WriteCasesJSONLAtomic: %v", err)
	}
	rawSummary, err := os.ReadFile(summaryPath)
	if err != nil {
		t.Fatal(err)
	}
	if strings.Contains(string(rawSummary), "supersecret") {
		t.Fatal("secret leaked into written summary")
	}
	rawJSONL, err := os.ReadFile(jsonlPath)
	if err != nil {
		t.Fatal(err)
	}
	lines := strings.Split(strings.TrimSpace(string(rawJSONL)), "\n")
	if len(lines) != 1 {
		t.Fatalf("expected 1 JSONL line, got %d", len(lines))
	}

	badPath := filepath.Join(dir, "bad.json")
	bad := sampleDirectSummary("locomo", true)
	bad.Results[0].Question = "unredacted"
	if err := WriteDirectSummaryAtomic(badPath, bad); err == nil {
		t.Fatal("expected invalid summary write to fail")
	}
	if _, err := os.Stat(badPath); !os.IsNotExist(err) {
		t.Fatalf("invalid summary left file behind: %v", err)
	}
}
