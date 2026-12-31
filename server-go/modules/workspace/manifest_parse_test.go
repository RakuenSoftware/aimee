package workspace

import (
	"encoding/json"
	"strings"
	"testing"

	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

func TestParseWorkspaceManifestFullAndDefaults(t *testing.T) {
	t.Parallel()
	raw := `id: example-workspace
repos:
  - id: stable-myrepo
    url: https://github.com/example/myrepo.git
    path: ./repos/myrepo
  - url: https://github.com/example/other.git
dependencies:
  c:
    apt:
      - libssl-dev
      - cmake
  python:
    pip:
      - requests
      - flask
  js:
    npm:
      - install
  rust:
    cargo:
      - serde
  mac:
    brew:
      - jq
  custom:
    apk:
      - curl
secrets:
  - name: GITHUB_TOKEN
    description: PAT for private repos
  - name: API_KEY
quickstart:
  index: false
  generate_rules: true
`
	got := ParseWorkspaceManifest(raw)
	if !got.Valid {
		t.Fatal("expected valid manifest")
	}
	if got.ID != "example-workspace" {
		t.Fatalf("id = %q", got.ID)
	}
	if len(got.Repos) != 2 || got.Repos[0].ID != "stable-myrepo" ||
		got.Repos[0].URL != "https://github.com/example/myrepo.git" ||
		got.Repos[0].Path != "./repos/myrepo" || got.Repos[1].ID != "" || got.Repos[1].Path != "" {
		t.Fatalf("repos = %#v", got.Repos)
	}
	wantDeps := []string{
		"apt-get install -y libssl-dev cmake",
		"pip install requests flask",
		"npm install",
		"cargo add serde",
		"brew install jq",
		"apk install curl",
	}
	if len(got.DepCmds) != len(wantDeps) {
		t.Fatalf("dep_cmds = %#v, want %#v", got.DepCmds, wantDeps)
	}
	for i, want := range wantDeps {
		if got.DepCmds[i] != want {
			t.Fatalf("dep_cmds[%d] = %q, want %q", i, got.DepCmds[i], want)
		}
	}
	if len(got.Secrets) != 2 || got.Secrets[0].Name != "GITHUB_TOKEN" ||
		got.Secrets[0].Description != "PAT for private repos" || got.Secrets[1].Name != "API_KEY" {
		t.Fatalf("secrets = %#v", got.Secrets)
	}
	if got.Index != false || got.GenerateRules != true {
		t.Fatalf("quickstart = (index=%v, generate_rules=%v)", got.Index, got.GenerateRules)
	}
}

func TestParseWorkspaceManifestNPMExplicitAndDefaults(t *testing.T) {
	t.Parallel()
	got := ParseWorkspaceManifest("dependencies:\n  js:\n    npm:\n      - lodash\n      - express\n")
	if !got.Valid || len(got.DepCmds) != 1 || got.DepCmds[0] != "npm install lodash express" {
		t.Fatalf("got = %#v", got)
	}
	if !got.Index || !got.GenerateRules {
		t.Fatalf("defaults should be true: %#v", got)
	}
}

func TestParseWorkspaceManifestStrictIdentities(t *testing.T) {
	t.Parallel()
	cases := []struct {
		name string
		yaml string
	}{
		{"space in id", "id: invalid identity\n"},
		{"numeric id", "id: 42\n"},
		{"duplicate repo ids", "repos:\n  - id: dup\n    url: https://example.test/a.git\n  - id: dup\n    url: https://example.test/b.git\n"},
		{"repo id collides with workspace id", "id: same\nrepos:\n  - id: same\n    url: https://example.test/a.git\n"},
		{"identified repo missing url", "repos:\n  - id: stable-but-incomplete\n"},
		{"invalid id on repo missing url", "repos:\n  - id: bad id\n    path: ./missing-url\n"},
		{"malformed yaml", "repos:\n  - [unclosed\n"},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			t.Parallel()
			got := ParseWorkspaceManifest(tc.yaml)
			if got.Valid {
				t.Fatalf("expected invalid manifest for %s, got %#v", tc.name, got)
			}
		})
	}
}

func TestHandleManifestParseWireContract(t *testing.T) {
	t.Parallel()
	reqBytes, err := json.Marshal(ManifestParseRequest{
		Version: 1,
		YAML:    "id: demo\nrepos:\n  - url: https://example.test/r.git\n",
	})
	if err != nil {
		t.Fatal(err)
	}
	respBytes, status := Handle(ring.ModuleInvocation{StageID: StageManifestParse}, reqBytes)
	if status != ring.ModuleStatusOK {
		t.Fatalf("status = %v, want OK", status)
	}
	var resp ManifestParseResponse
	if err := json.Unmarshal(respBytes, &resp); err != nil {
		t.Fatal(err)
	}
	if !resp.Valid || resp.ID != "demo" || len(resp.Repos) != 1 || !resp.Index || !resp.GenerateRules {
		t.Fatalf("resp = %#v", resp)
	}

	// Bad version is rejected at wire level.
	if _, status := Handle(ring.ModuleInvocation{StageID: StageManifestParse}, []byte(`{"version":2,"yaml":""}`)); status != ring.ModuleStatusInvalidRequest {
		t.Fatalf("bad version status = %v, want InvalidRequest", status)
	}
	// Empty/comment YAML succeeds with defaults.
	emptyReq, _ := json.Marshal(ManifestParseRequest{Version: 1, YAML: "# only a comment\n"})
	emptyRespBytes, status := Handle(ring.ModuleInvocation{StageID: StageManifestParse}, emptyReq)
	if status != ring.ModuleStatusOK || !strings.Contains(string(emptyRespBytes), `"valid":true`) {
		t.Fatalf("empty yaml status=%v body=%s", status, string(emptyRespBytes))
	}
}
