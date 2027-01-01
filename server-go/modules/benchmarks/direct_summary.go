package benchmarks

import (
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"math"
	"os"
	"path/filepath"
	"sort"
	"strings"
)

// CoverageLimits records caps that were in force during a direct-track run.
// Zero means unbounded, matching benchmarks/common/result_schema.py.
type CoverageLimits struct {
	MaxSamples   int `json:"max_samples"`
	MaxQuestions int `json:"max_questions"`
}

// CoverageCounts records exact sample and question counts executed.
type CoverageCounts struct {
	SamplesRun        int `json:"samples_run"`
	QuestionsRun      int `json:"questions_run"`
	ExcludedQuestions int `json:"excluded_questions"`
	FailedQuestions   int `json:"failed_questions"`
}

// CoverageBlock matches benchmarks/common/result_schema.py make_coverage().
type CoverageBlock struct {
	Complete bool           `json:"complete"`
	Limits   CoverageLimits `json:"limits"`
	Counts   CoverageCounts `json:"counts"`
}

// CleanupOutcome records whether every disposable evaluation session closed cleanly.
type CleanupOutcome struct {
	OK             bool   `json:"ok"`
	SessionsClosed int    `json:"sessions_closed"`
	Error          string `json:"error,omitempty"`
}

// DirectLatencySummary holds nearest-rank latency percentiles in milliseconds.
type DirectLatencySummary struct {
	P50MS   float64 `json:"p50_ms"`
	P95MS   float64 `json:"p95_ms"`
	P99MS   float64 `json:"p99_ms"`
	MinMS   float64 `json:"min_ms"`
	MaxMS   float64 `json:"max_ms"`
	Queries int     `json:"queries"`
}

// DirectMetricsSummary holds aggregate retrieval metrics for a direct-track run.
type DirectMetricsSummary struct {
	MRR             *float64 `json:"mrr"`
	NDCG5           *float64 `json:"ndcg_5"`
	NDCG10          *float64 `json:"ndcg_10"`
	Recall5         *float64 `json:"recall_5"`
	Recall10        *float64 `json:"recall_10"`
	Cases           int      `json:"cases"`
	OverallAccuracy float64  `json:"overall_accuracy"`
}

// DirectCaseRow is one schema-valid direct-track case record matching
// benchmarks/common/result_schema.py validate_direct_result().
// Question and GoldAnswer are always kept empty after redaction so private
// corpus text never enters published artifacts.
type DirectCaseRow struct {
	System            string   `json:"system"`
	Track             string   `json:"track"`
	GitCommit         string   `json:"git_commit"`
	QuestionID        string   `json:"question_id"`
	Question          string   `json:"question"`
	GoldAnswer        string   `json:"gold_answer"`
	Verdict           string   `json:"verdict"`
	RetrievalLatencyS float64  `json:"retrieval_latency_s"`
	RetrievedIDs      []string `json:"retrieved_ids"`
	Citations         []string `json:"citations"`
	Category          *int     `json:"category,omitempty"`
	Subset            string   `json:"subset,omitempty"`
	Answerable        *bool    `json:"answerable"`
	RunStatus         string   `json:"run_status"`
	UnscoredReason    string   `json:"unscored_reason,omitempty"`
}

// DirectSummary is the atomic direct-track summary emitted by aimee-memory-eval
// and validated by benchmarks/common/result_schema.py and verify_scores.py.
type DirectSummary struct {
	Status           string               `json:"status"`
	System           string               `json:"system"`
	Track            string               `json:"track"`
	Suite            string               `json:"suite"`
	Dataset          string               `json:"dataset"`
	DatasetHash      string               `json:"dataset_hash"`
	DatasetSHA256    string               `json:"dataset_sha256"`
	GitCommit        string               `json:"git_commit"`
	ConfigDigest     string               `json:"config_digest"`
	FixturePolicy    string               `json:"fixture_policy"`
	Cancelled        bool                 `json:"cancelled"`
	Cleanup          CleanupOutcome       `json:"cleanup"`
	Coverage         CoverageBlock        `json:"coverage"`
	DatasetInventory any                  `json:"dataset_inventory,omitempty"`
	Metrics          DirectMetricsSummary `json:"metrics"`
	Latency          DirectLatencySummary `json:"latency"`
	LatencyScope     string               `json:"latency_scope"`
	Summary          map[string]any       `json:"summary"`
	Results          []DirectCaseRow      `json:"results"`
}

// DirectConfigDigest hashes normalized evaluation configuration without
// persisting raw embedding commands, URLs, or credentials in output files.
func DirectConfigDigest(suite string, embeddingDim int, embeddingCommand string) string {
	h := sha256.New()
	_, _ = fmt.Fprintf(h, "suite=%s\nembedding_dim=%d\nembedding_command_sha256=%x\n",
		strings.TrimSpace(suite), embeddingDim, sha256.Sum256([]byte(strings.TrimSpace(embeddingCommand))))
	return hex.EncodeToString(h.Sum(nil))
}

// MakeCoverage builds a self-consistent CoverageBlock. A run is complete only
// when no sample/question cap was set and zero questions were excluded or failed.
func MakeCoverage(maxSamples, maxQuestions, samplesRun, questionsRun, excludedQuestions, failedQuestions int) CoverageBlock {
	capped := maxSamples != 0 || maxQuestions != 0 || excludedQuestions != 0 || failedQuestions != 0
	return CoverageBlock{
		Complete: !capped,
		Limits: CoverageLimits{
			MaxSamples:   maxSamples,
			MaxQuestions: maxQuestions,
		},
		Counts: CoverageCounts{
			SamplesRun:        samplesRun,
			QuestionsRun:      questionsRun,
			ExcludedQuestions: excludedQuestions,
			FailedQuestions:   failedQuestions,
		},
	}
}

// SummarizeLatencies computes nearest-rank p50/p95/p99/min/max latency in ms.
func SummarizeLatencies(latenciesMS []float64) (DirectLatencySummary, error) {
	if len(latenciesMS) == 0 {
		return DirectLatencySummary{}, errors.New("latency summary requires at least one measurement")
	}
	sorted := make([]float64, len(latenciesMS))
	for i, v := range latenciesMS {
		if math.IsNaN(v) || math.IsInf(v, 0) || v < 0 {
			return DirectLatencySummary{}, fmt.Errorf("invalid latency value at index %d", i)
		}
		sorted[i] = v
	}
	sort.Float64s(sorted)
	pct := func(p float64) float64 {
		idx := int(math.Ceil(float64(len(sorted))*p)) - 1
		if idx < 0 {
			idx = 0
		}
		if idx >= len(sorted) {
			idx = len(sorted) - 1
		}
		return sorted[idx]
	}
	return DirectLatencySummary{
		P50MS:   pct(0.50),
		P95MS:   pct(0.95),
		P99MS:   pct(0.99),
		MinMS:   sorted[0],
		MaxMS:   sorted[len(sorted)-1],
		Queries: len(sorted),
	}, nil
}

// RedactPrivateFields strips raw question and gold-answer text from a case row
// and normalizes slice fields so private corpus text is never emitted.
func RedactPrivateFields(row *DirectCaseRow) {
	if row == nil {
		return
	}
	row.Question = ""
	row.GoldAnswer = ""
	if row.RetrievedIDs == nil {
		row.RetrievedIDs = []string{}
	}
	if row.Citations == nil {
		row.Citations = []string{}
	}
}

// ValidateDirectSummary verifies schema invariants, deterministic unique IDs,
// non-contradictory coverage, and private-field redaction.
func ValidateDirectSummary(s DirectSummary) error {
	if s.Track != "direct" {
		return errors.New("direct summary track must be 'direct'")
	}
	if strings.TrimSpace(s.System) == "" || strings.TrimSpace(s.Dataset) == "" {
		return errors.New("direct summary requires system and dataset")
	}
	if len(s.DatasetSHA256) != 64 || s.DatasetHash != s.DatasetSHA256 {
		return errors.New("direct summary requires matching 64-char dataset SHA-256")
	}
	if len(s.ConfigDigest) != 64 {
		return errors.New("direct summary requires 64-char config_digest")
	}
	if strings.TrimSpace(s.GitCommit) == "" {
		return errors.New("direct summary requires git_commit")
	}
	if s.Coverage.Limits.MaxSamples < 0 || s.Coverage.Limits.MaxQuestions < 0 ||
		s.Coverage.Counts.SamplesRun < 0 || s.Coverage.Counts.QuestionsRun < 0 ||
		s.Coverage.Counts.ExcludedQuestions < 0 || s.Coverage.Counts.FailedQuestions < 0 {
		return errors.New("coverage fields must be non-negative")
	}
	capped := s.Coverage.Limits.MaxSamples != 0 || s.Coverage.Limits.MaxQuestions != 0 ||
		s.Coverage.Counts.ExcludedQuestions != 0 || s.Coverage.Counts.FailedQuestions != 0
	if s.Coverage.Complete == capped {
		return errors.New("coverage.complete contradicts coverage limits/counts")
	}
	if len(s.Results) != s.Coverage.Counts.QuestionsRun {
		return errors.New("results length disagrees with coverage.counts.questions_run")
	}
	seen := make(map[string]bool, len(s.Results))
	isLocomo := s.Dataset == "locomo"
	for i, row := range s.Results {
		if row.System != s.System || row.Track != "direct" {
			return fmt.Errorf("row %d: invalid system or track", i)
		}
		if row.QuestionID == "" || seen[row.QuestionID] {
			return fmt.Errorf("row %d: empty or duplicate question_id %q", i, row.QuestionID)
		}
		seen[row.QuestionID] = true
		if row.Question != "" || row.GoldAnswer != "" {
			return fmt.Errorf("row %d: private fields must be redacted", i)
		}
		if row.Verdict != "CORRECT" && row.Verdict != "WRONG" {
			return fmt.Errorf("row %d: invalid verdict %q", i, row.Verdict)
		}
		if math.IsNaN(row.RetrievalLatencyS) || math.IsInf(row.RetrievalLatencyS, 0) || row.RetrievalLatencyS < 0 {
			return fmt.Errorf("row %d: invalid retrieval_latency_s", i)
		}
		if row.RetrievedIDs == nil || row.Citations == nil {
			return fmt.Errorf("row %d: retrieved_ids and citations must be non-nil", i)
		}
		if isLocomo && row.Category == nil {
			return fmt.Errorf("row %d: locomo row missing category", i)
		}
		if !isLocomo && strings.TrimSpace(row.Subset) == "" {
			return fmt.Errorf("row %d: non-locomo row missing subset", i)
		}
		switch row.RunStatus {
		case "ok", "timeout", "invalid", "infrastructure_error":
		default:
			return fmt.Errorf("row %d: invalid run_status %q", i, row.RunStatus)
		}
	}
	return nil
}

// ValidateBaselineEligibility mechanically refuses baseline updates or drift-gate
// promotion on any incomplete, capped, cancelled, or failed-cleanup run.
func ValidateBaselineEligibility(s DirectSummary) error {
	if err := ValidateDirectSummary(s); err != nil {
		return err
	}
	if s.Status != "ok" {
		return fmt.Errorf("baseline refused: run status is %q, want ok", s.Status)
	}
	if s.Cancelled {
		return errors.New("baseline refused: run was cancelled")
	}
	if !s.Cleanup.OK || s.Cleanup.Error != "" {
		return fmt.Errorf("baseline refused: disposable store cleanup failed (%s)", s.Cleanup.Error)
	}
	if !s.Coverage.Complete {
		return fmt.Errorf(
			"baseline refused: incomplete coverage (max_samples=%d max_questions=%d excluded=%d failed=%d)",
			s.Coverage.Limits.MaxSamples,
			s.Coverage.Limits.MaxQuestions,
			s.Coverage.Counts.ExcludedQuestions,
			s.Coverage.Counts.FailedQuestions,
		)
	}
	if len(s.Results) == 0 {
		return errors.New("baseline refused: zero results")
	}
	for _, row := range s.Results {
		if row.RunStatus != "ok" {
			return fmt.Errorf("baseline refused: case %q has run_status %q", row.QuestionID, row.RunStatus)
		}
	}
	return nil
}

func writeAtomic(path string, payload []byte) (err error) {
	if strings.TrimSpace(path) == "" {
		return errors.New("output path is empty")
	}
	dir := filepath.Dir(path)
	if err := os.MkdirAll(dir, 0o755); err != nil {
		return err
	}
	f, err := os.CreateTemp(dir, ".aimee-bench-*")
	if err != nil {
		return err
	}
	tmp := f.Name()
	defer func() {
		if err != nil {
			_ = os.Remove(tmp)
		}
	}()
	if _, err = f.Write(payload); err == nil {
		err = f.Sync()
	}
	if closeErr := f.Close(); closeErr != nil && err == nil {
		err = closeErr
	}
	if err != nil {
		return err
	}
	return os.Rename(tmp, path)
}

// WriteDirectSummaryAtomic validates and atomically writes a DirectSummary JSON file.
func WriteDirectSummaryAtomic(path string, s DirectSummary) error {
	if err := ValidateDirectSummary(s); err != nil {
		return err
	}
	payload, err := json.MarshalIndent(s, "", "  ")
	if err != nil {
		return err
	}
	return writeAtomic(path, append(payload, '\n'))
}

// WriteCasesJSONLAtomic atomically writes redacted per-case JSONL rows.
func WriteCasesJSONLAtomic(path string, rows []DirectCaseRow) error {
	var buf strings.Builder
	for i, row := range rows {
		if row.Question != "" || row.GoldAnswer != "" {
			return fmt.Errorf("row %d: private fields must be redacted before writing JSONL", i)
		}
		line, err := json.Marshal(row)
		if err != nil {
			return err
		}
		buf.Write(line)
		buf.WriteByte('\n')
	}
	return writeAtomic(path, []byte(buf.String()))
}
