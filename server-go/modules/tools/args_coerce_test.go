package tools

import (
	"encoding/json"
	"testing"

	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

func TestArgsCanonicalizeStage(t *testing.T) {
	schema := map[string]any{
		"type": "object",
		"properties": map[string]any{
			"path":    map[string]any{"type": "string"},
			"limit":   map[string]any{"type": "integer"},
			"ratio":   map[string]any{"type": "number"},
			"verbose": map[string]any{"type": "boolean"},
			"tags":    map[string]any{"type": "array", "items": map[string]any{"type": "integer"}},
			"meta":    map[string]any{"type": "object"},
		},
	}
	argsJSON, _ := json.Marshal(map[string]any{
		"filepath": "/tmp/a.txt",
		"limit":    "42",
		"ratio":    "3.5",
		"verbose":  "true",
		"tags":     "7",
		"meta":     `{"k":"v"}`,
	})
	reqBytes, _ := json.Marshal(ArgsCanonicalizeRequest{
		Version: 1,
		Schema:  schema,
		Args:    json.RawMessage(argsJSON),
	})
	reply, status := Handle(ring.ModuleInvocation{StageID: StageArgsCanonicalize}, reqBytes)
	if status != ring.ModuleStatusOK {
		t.Fatalf("status=%v, want OK", status)
	}
	var resp ArgsCanonicalizeResponse
	if err := json.Unmarshal(reply, &resp); err != nil {
		t.Fatalf("unmarshal reply: %v", err)
	}
	out, ok := resp.Args.(map[string]any)
	if !ok {
		t.Fatalf("expected object args, got %T", resp.Args)
	}
	if out["path"] != "/tmp/a.txt" {
		t.Fatalf("alias not resolved: %#v", out)
	}
	if _, stillAlias := out["filepath"]; stillAlias {
		t.Fatalf("alias key survived: %#v", out)
	}
	if out["limit"] != float64(42) || out["ratio"] != 3.5 || out["verbose"] != true {
		t.Fatalf("scalar coercion failed: %#v", out)
	}
	tags, ok := out["tags"].([]any)
	if !ok || len(tags) != 1 || tags[0] != float64(7) {
		t.Fatalf("array coercion failed: %#v", out["tags"])
	}
	meta, ok := out["meta"].(map[string]any)
	if !ok || meta["k"] != "v" {
		t.Fatalf("object coercion failed: %#v", out["meta"])
	}

	// Declared alias property must not be rewritten when schema owns it.
	ownAliasSchema := map[string]any{
		"type": "object",
		"properties": map[string]any{
			"file": map[string]any{"type": "string"},
			"path": map[string]any{"type": "string"},
		},
	}
	kept := CanonicalizeToolArgs(ownAliasSchema, map[string]any{"file": "keep.txt"}).(map[string]any)
	if kept["file"] != "keep.txt" || kept["path"] != nil {
		t.Fatalf("declared alias property was rewritten: %#v", kept)
	}

	// Invalid request version rejected.
	if _, st := Handle(ring.ModuleInvocation{StageID: StageArgsCanonicalize}, []byte(`{"version":2,"args":{}}`)); st != ring.ModuleStatusInvalidRequest {
		t.Fatalf("expected InvalidRequest for bad version, got %v", st)
	}
}

func TestArgsCanonicalizePreservesUnchangedKeyOrder(t *testing.T) {
	rawArgs := `{"role":"diagnose","persona":"engineer","via":"native-delegate-child","tools":true,"prompt":"Read README.md"}`
	req := `{"version":1,"schema":{"type":"object","properties":{"role":{"type":"string"},"persona":{"type":"string"},"via":{"type":"string"},"tools":{"type":"boolean"},"prompt":{"type":"string"}}},"args":` + rawArgs + `}`
	reply, status := Handle(ring.ModuleInvocation{StageID: StageArgsCanonicalize}, []byte(req))
	if status != ring.ModuleStatusOK {
		t.Fatalf("status=%v, want OK", status)
	}
	var resp struct {
		Args json.RawMessage `json:"args"`
	}
	if err := json.Unmarshal(reply, &resp); err != nil {
		t.Fatalf("unmarshal reply: %v", err)
	}
	if string(resp.Args) != rawArgs {
		t.Fatalf("unchanged args altered:\n got: %s\nwant: %s", string(resp.Args), rawArgs)
	}
}
