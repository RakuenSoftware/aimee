package tools

import (
	"encoding/json"
	"testing"

	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

func TestOSVInferTargetFromArgv(t *testing.T) {
	cases := []struct {
		argv    []string
		wantOK  bool
		eco     string
		name    string
		version string
	}{
		{[]string{"/usr/bin/npx", "-y", "@scope/pkg@1.2.3"}, true, "npm", "@scope/pkg", "1.2.3"},
		{[]string{"bunx", "evil-pkg"}, true, "npm", "evil-pkg", ""},
		{[]string{"pnpm", "dlx", "--quiet", "foo@2.0"}, true, "npm", "foo", "2.0"},
		{[]string{"uvx", "--from", "mcp-server"}, true, "PyPI", "mcp-server", ""},
		{[]string{"uv", "tool", "run", "pkg@0.5"}, true, "PyPI", "pkg", "0.5"},
		{[]string{"python3", "script.py"}, false, "", "", ""},
	}
	for _, tc := range cases {
		got, ok := OSVInferTargetFromArgv(tc.argv)
		if ok != tc.wantOK {
			t.Fatalf("argv=%v ok=%v, want %v", tc.argv, ok, tc.wantOK)
		}
		if ok && (got.Ecosystem != tc.eco || got.Name != tc.name || got.Version != tc.version) {
			t.Fatalf("argv=%v got=%+v, want {%s %s %s}", tc.argv, got, tc.eco, tc.name, tc.version)
		}
	}
}

func TestOSVStageDispatch(t *testing.T) {
	reqBytes, _ := json.Marshal(OSVCheckRequest{
		Version: 1,
		Op:      "check_response",
		RawJSON: `{"vulns":[{"id":"GHSA-1234"},{"id":"MAL-2026-0001"},{"id":"MAL-2026-0002"}]}`,
	})
	reply, status := Handle(ring.ModuleInvocation{StageID: StageOSVCheck}, reqBytes)
	if status != ring.ModuleStatusOK {
		t.Fatalf("status=%v, want OK", status)
	}
	var resp OSVCheckResponse
	if err := json.Unmarshal(reply, &resp); err != nil {
		t.Fatal(err)
	}
	if !resp.HasMalware || resp.AdvisoryIDs != "MAL-2026-0001, MAL-2026-0002" {
		t.Fatalf("unexpected resp: %+v", resp)
	}
	if _, st := Handle(ring.ModuleInvocation{StageID: StageOSVCheck}, []byte(`{"version":2,"op":"infer_target"}`)); st != ring.ModuleStatusInvalidRequest {
		t.Fatalf("bad version status=%v, want InvalidRequest", st)
	}
}
