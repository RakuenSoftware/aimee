package tools

import (
	"bufio"
	"bytes"
	"encoding/json"
	"strings"
	"testing"

	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

func TestLSPFramingAndDiagnostics(t *testing.T) {
	var buf bytes.Buffer
	payload := []byte(`{"jsonrpc":"2.0","method":"textDocument/publishDiagnostics","params":{"uri":"file:///src/app.go","diagnostics":[{"severity":1,"message":"undefined: foo","range":{"start":{"line":9,"character":4}}},{"severity":2,"message":"unused var","range":{"start":{"line":12,"character":1}}}]}}`)
	if err := LSPFrameWrite(&buf, payload); err != nil {
		t.Fatal(err)
	}
	got, err := LSPFrameRead(bufio.NewReader(&buf), 1<<20)
	if err != nil || !bytes.Equal(got, payload) {
		t.Fatalf("frame round-trip failed: err=%v got=%q", err, got)
	}

	reqBytes, _ := json.Marshal(LSPBridgeRequest{
		Version: 1,
		Op:      "parse_diagnostics",
		RawJSON: string(got),
		Max:     10,
	})
	reply, status := Handle(ring.ModuleInvocation{StageID: StageLSPBridge}, reqBytes)
	if status != ring.ModuleStatusOK {
		t.Fatalf("status = %d", status)
	}
	var resp LSPBridgeResponse
	if err := json.Unmarshal(reply, &resp); err != nil {
		t.Fatal(err)
	}
	if len(resp.Diagnostics) != 2 || resp.Diagnostics[0].Line != 10 || resp.Diagnostics[0].Col != 5 || resp.Diagnostics[0].File != "/src/app.go" {
		t.Fatalf("diagnostics = %+v", resp.Diagnostics)
	}

	rendered := LSPRenderContext("/src/app.go", resp.Diagnostics, []LSPLocation{{File: "/src/def.go", Line: 3, Col: 1}}, nil)
	if !strings.Contains(rendered, "[error] undefined: foo") || !strings.Contains(rendered, "/src/def.go:3:1") {
		t.Fatalf("rendered = %q", rendered)
	}
}
