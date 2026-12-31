package git

import (
	"encoding/json"
	"strings"
	"testing"

	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

func TestParseVerifyConfigFullAndNormalization(t *testing.T) {
	t.Parallel()
	yamlDoc := `
# project config
verify:
  enforce: true
  incremental: true
  always_run_globs: Makefile,src/headers/*
  steps:
    - name: build
      run: make build
      tier: mechanical
    - name: unit-tests
      run: make unit-tests
      after: build
      paths: src/*
      scope: changed
    - name: build-integrity
      run: make build-integrity
      after: build

env_check:
  - gcc
  - go
`
	resp := ParseVerifyConfig(yamlDoc)
	if !resp.Configured || !resp.Enforce || !resp.Incremental || resp.Incomplete {
		t.Fatalf("unexpected header flags: %#v", resp)
	}
	if resp.AlwaysRunGlobs != "Makefile,src/headers/*" {
		t.Fatalf("always_run_globs = %q", resp.AlwaysRunGlobs)
	}
	if len(resp.Steps) != 3 {
		t.Fatalf("steps len = %d, want 3", len(resp.Steps))
	}
	if resp.Steps[1].Paths != "src/*" || !resp.Steps[1].ScopeChanged {
		t.Fatalf("unit-tests step = %#v", resp.Steps[1])
	}
	if resp.Steps[2].After != "unit-tests" {
		t.Fatalf("build-integrity after = %q, want unit-tests", resp.Steps[2].After)
	}
	if len(resp.EnvChecks) != 2 || resp.EnvChecks[0] != "gcc" || resp.EnvChecks[1] != "go" {
		t.Fatalf("env_checks = %#v", resp.EnvChecks)
	}
}

func TestParseVerifyConfigIncompleteGuards(t *testing.T) {
	t.Parallel()
	cases := []struct {
		name string
		yaml string
	}{
		{"dangling name", "verify:\n  steps:\n    - name: orphan\n"},
		{"quoted run", "verify:\n  steps:\n    - name: lint\n      run: \"make lint\"\n"},
		{"unknown key in steps", "verify:\n  steps:\n    - name: lint\n      run: make lint\n      bogus: 1\n"},
		{"overlong line", "verify:\n  steps:\n    - name: lint\n      run: " + strings.Repeat("a", 1100) + "\n"},
	}
	for _, tc := range cases {
		if r := ParseVerifyConfig(tc.yaml); !r.Incomplete {
			t.Fatalf("%s: expected incomplete=true, got %#v", tc.name, r)
		}
	}
	if r := ParseVerifyConfig("other:\n  foo: bar\n"); r.Configured {
		t.Fatalf("expected configured=false, got %#v", r)
	}
}

func TestVerifyConfigParseStageWireContract(t *testing.T) {
	t.Parallel()
	reqBytes, _ := json.Marshal(VerifyConfigParseRequest{
		Version: 1,
		YAML:    "verify:\n  enforce: true\n",
	})
	respBytes, status := Handle(ring.ModuleInvocation{StageID: StageVerifyConfigParse}, reqBytes)
	if status != ring.ModuleStatusOK {
		t.Fatalf("status = %v, want OK", status)
	}
	var resp VerifyConfigParseResponse
	if err := json.Unmarshal(respBytes, &resp); err != nil {
		t.Fatal(err)
	}
	if !resp.Configured || !resp.Enforce || resp.Incomplete {
		t.Fatalf("resp = %#v", resp)
	}
	if _, status := Handle(ring.ModuleInvocation{StageID: StageVerifyConfigParse}, []byte(`{"version":2,"yaml":""}`)); status != ring.ModuleStatusInvalidRequest {
		t.Fatalf("bad version status = %v", status)
	}
}
