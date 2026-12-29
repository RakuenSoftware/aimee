package engine

import (
	"context"
	"encoding/json"
	"net"
	"net/http"
	"os"
	"path/filepath"
	"strings"
	"testing"

	"github.com/RakuenSoftware/aimee/server-go/modules/workflows/wfe"
	"github.com/RakuenSoftware/aimee/server-go/modules/workflows/workflowstore"
	"github.com/RakuenSoftware/aimee/server-go/modules/workflows/workflowstore/workflowstoretest"
)

func TestHTTPForgeTriStateMergeableAndCIDetail(t *testing.T) {
	socket := filepath.Join(t.TempDir(), "forge.sock")
	listener, err := net.Listen("unix", socket)
	if err != nil {
		t.Fatal(err)
	}
	defer listener.Close()

	mergeableVal := -1
	server := &http.Server{Handler: http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		var request map[string]any
		if err := json.NewDecoder(r.Body).Decode(&request); err != nil {
			t.Fatal(err)
		}
		switch request["op"] {
		case "info":
			_ = json.NewEncoder(w).Encode(map[string]any{"ok": true, "mergeable": mergeableVal})
		case "ci":
			_ = json.NewEncoder(w).Encode(map[string]any{
				"ok":     true,
				"state":  "failed",
				"detail": "unit-tests (run go test); lint (check formatting)",
			})
		default:
			t.Fatalf("unexpected op %v", request["op"])
		}
	})}
	go server.Serve(listener)
	defer server.Close()

	forge, err := NewHTTPForge(HTTPForgeConfig{UnixSocket: socket})
	if err != nil {
		t.Fatal(err)
	}

	state, err := forge.MergeableStatus(t.Context(), "/tmp/wt", "https://github.com/org/repo/pull/42")
	if err != nil || state != MergeableUnknown {
		t.Fatalf("mergeable=-1: state=%v err=%v, want MergeableUnknown", state, err)
	}
	mergeableVal = 0
	state, err = forge.MergeableStatus(t.Context(), "/tmp/wt", "https://github.com/org/repo/pull/42")
	if err != nil || state != MergeableConflicting {
		t.Fatalf("mergeable=0: state=%v err=%v, want MergeableConflicting", state, err)
	}
	mergeableVal = 1
	state, err = forge.MergeableStatus(t.Context(), "/tmp/wt", "https://github.com/org/repo/pull/42")
	if err != nil || state != MergeableReady {
		t.Fatalf("mergeable=1: state=%v err=%v, want MergeableReady", state, err)
	}

	ciState, detail, err := forge.CIDetail(t.Context(), "/tmp/wt", "https://github.com/org/repo/pull/42")
	if err != nil || ciState != CIFailed || !strings.Contains(detail, "unit-tests") {
		t.Fatalf("CIDetail = (%q, %q, %v)", ciState, detail, err)
	}
}

type alwaysPendingCIRunner struct{}

func (alwaysPendingCIRunner) Run(_ context.Context, _ StepRequest) (StepResult, error) {
	return StepResult{Status: StepPending, PauseReason: "ci_pending"}, nil
}

func TestCountPendingPollsSinceProgress(t *testing.T) {
	events := []workflowstore.Event{
		{Stage: "impl", Kind: "advance", Detail: "done"},
		{Stage: "ci_gate", Kind: "pause", Detail: "ci_pending"},
		{Stage: "ci_gate", Kind: "resume", Detail: "transient"},
		{Stage: "ci_gate", Kind: "pause", Detail: "ci_pending: still running"},
		{Stage: "ci_gate", Kind: "resume", Detail: "transient"},
		{Stage: "ci_gate", Kind: "pause", Detail: "ci_pending"},
	}
	if got := countPendingPollsSinceProgress(events, "ci_gate", "ci_pending"); got != 3 {
		t.Fatalf("count = %d, want 3", got)
	}
	// A stage loop resets the pending poll streak.
	events = append(events, workflowstore.Event{Stage: "ci_gate", Kind: "loop", Detail: "CI failed"})
	events = append(events, workflowstore.Event{Stage: "ci_gate", Kind: "pause", Detail: "ci_pending"})
	if got := countPendingPollsSinceProgress(events, "ci_gate", "ci_pending"); got != 1 {
		t.Fatalf("count after loop = %d, want 1", got)
	}
}

func TestEngineEscalatesStuckCIPendingAfterPollLimit(t *testing.T) {
	dir := t.TempDir()
	wfDir := filepath.Join(dir, "workflows")
	if err := os.MkdirAll(wfDir, 0o700); err != nil {
		t.Fatal(err)
	}
	definition := []byte("name: ci-wait-test\nstart: ci_gate\nnodes:\n  - id: ci_gate\n    block: author.proposal\n")
	if err := os.WriteFile(filepath.Join(wfDir, "ci-wait-test.yaml"), definition, 0o600); err != nil {
		t.Fatal(err)
	}
	report := wfe.Report(definition)
	if !report.Valid {
		t.Fatalf("invalid test workflow: %s", report.Error)
	}
	def := report.Def
	db, err := workflowstoretest.Open(t, filepath.Join(dir, "aimee.db"))
	if err != nil {
		t.Fatal(err)
	}
	defer db.Close()
	artifacts, err := wfe.NewArtifactStore(filepath.Join(dir, "artifacts"))
	if err != nil {
		t.Fatal(err)
	}
	eng, err := New(db, artifacts, wfDir, alwaysPendingCIRunner{})
	if err != nil {
		t.Fatal(err)
	}
	eng.SetMaxPendingPolls(3)

	if err := db.CreateWorkItem(t.Context(), workflowstore.CreateWorkItem{
		ID:              "wi_ci_timeout",
		Repo:            dir,
		ProposalPath:    "proposal.md",
		WorkflowName:    "ci-wait-test",
		WorkflowVersion: def.Version,
		StartStage:      "ci_gate",
	}); err != nil {
		t.Fatal(err)
	}
	if err := artifacts.PutProposal("wi_ci_timeout", []byte("proposal")); err != nil {
		t.Fatal(err)
	}

	// Polls 1 and 2 remain transient ci_pending.
	for i := 1; i <= 2; i++ {
		res, err := eng.Advance(t.Context(), "wi_ci_timeout")
		if err != nil {
			t.Fatalf("poll %d: %v", i, err)
		}
		if !res.Parked || res.PauseReason != "ci_pending" {
			t.Fatalf("poll %d: res=%+v, want parked ci_pending", i, res)
		}
		if n, err := db.ResumeTransient(t.Context(), "ci_pending", 0); err != nil || n != 1 {
			t.Fatalf("resume transient %d: n=%d err=%v", i, n, err)
		}
	}

	// Poll 3 hits the cap and escalates to ci_timeout so the scheduler stops polling forever.
	res, err := eng.Advance(t.Context(), "wi_ci_timeout")
	if err != nil {
		t.Fatalf("poll 3: %v", err)
	}
	if !res.Parked || res.PauseReason != "ci_timeout" {
		t.Fatalf("poll 3: res=%+v, want parked ci_timeout", res)
	}
	// Escalated ci_timeout must be resumable by an operator.
	if err := db.Resume(t.Context(), "wi_ci_timeout"); err != nil {
		t.Fatalf("operator resume after ci_timeout: %v", err)
	}
}
