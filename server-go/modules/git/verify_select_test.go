package git

import (
	"encoding/json"
	"testing"

	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

func TestVerifyPathMatchParity(t *testing.T) {
	t.Parallel()
	cases := []struct {
		pattern string
		path    string
		want    bool
	}{
		{"**", "a/b/c.go", true},
		{"*", "a/b/c.go", true},
		{"src/**", "src/server/main.c", true},
		{"src/**", "src2/main.c", false},
		{"**/*.go", "server-go/modules/git/git.go", true},
		{"**/*.go", "server-go/modules/git/git.c", false},
		{"Makefile", "src/Makefile", true},
		{"*.c", "src/foo/bar.c", true},
		{"src/*.c", "src/foo/bar.c", true}, // POSIX fnmatch(..., 0) allows * across /
		{"", "a.c", false},
		{"*.c", "", false},
	}
	for _, tc := range cases {
		if got := VerifyPathMatch(tc.pattern, tc.path); got != tc.want {
			t.Fatalf("VerifyPathMatch(%q, %q) = %v, want %v", tc.pattern, tc.path, got, tc.want)
		}
	}
}

func TestVerifySelectStage(t *testing.T) {
	t.Parallel()
	reqBytes, _ := json.Marshal(VerifySelectRequest{
		Version:        1,
		ChangedPaths:   []string{"src/server/a.c", "docs/README.md"},
		AlwaysRunGlobs: "Makefile, *.mk",
		StepResults:    "c-tests:0,go-tests:0,lint:1",
		Steps: []VerifySelectStep{
			{Name: "c-tests", Paths: "src/**"},
			{Name: "go-tests", Paths: "server-go/**, **/*.go"},
			{Name: "lint", Paths: "frontend/**"},
			{Name: "always", Paths: ""},
		},
	})
	reply, status := Handle(ring.ModuleInvocation{StageID: StageVerifySelect}, reqBytes)
	if status != ring.ModuleStatusOK {
		t.Fatalf("status=%v, want OK", status)
	}
	var resp VerifySelectResponse
	if err := json.Unmarshal(reply, &resp); err != nil {
		t.Fatalf("unmarshal: %v", err)
	}
	if resp.RunAll {
		t.Fatalf("expected run_all=false")
	}
	if len(resp.Steps) != 4 {
		t.Fatalf("steps len=%d, want 4", len(resp.Steps))
	}
	if resp.Steps[0].Skip || resp.Steps[0].MatchedPaths != "src/server/a.c" {
		t.Fatalf("c-tests = %+v", resp.Steps[0])
	}
	if !resp.Steps[1].Skip || resp.Steps[1].MatchedPaths != "" {
		t.Fatalf("go-tests should skip: %+v", resp.Steps[1])
	}
	if resp.Steps[2].Skip {
		t.Fatalf("lint previously failed (rc=1), must not skip: %+v", resp.Steps[2])
	}
	if resp.Steps[3].Skip {
		t.Fatalf("step with empty paths must not skip: %+v", resp.Steps[3])
	}

	// Always-run glob forces run_all and prevents skipping even unchanged passing steps.
	reqAll, _ := json.Marshal(VerifySelectRequest{
		Version:        1,
		ChangedPaths:   []string{"src/Makefile"},
		AlwaysRunGlobs: "Makefile",
		StepResults:    "go-tests:0",
		Steps:          []VerifySelectStep{{Name: "go-tests", Paths: "server-go/**"}},
	})
	replyAll, status := Handle(ring.ModuleInvocation{StageID: StageVerifySelect}, reqAll)
	if status != ring.ModuleStatusOK {
		t.Fatalf("status=%v, want OK", status)
	}
	var respAll VerifySelectResponse
	_ = json.Unmarshal(replyAll, &respAll)
	if !respAll.RunAll || respAll.Steps[0].Skip {
		t.Fatalf("always_run_globs must force run_all: %+v", respAll)
	}
}
