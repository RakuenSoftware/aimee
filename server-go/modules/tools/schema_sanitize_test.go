package tools

import (
	"encoding/json"
	"testing"

	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

func TestSchemaSanitizeStage(t *testing.T) {
	reqBytes, _ := json.Marshal(SchemaSanitizeRequest{
		Version:  1,
		Provider: "anthropic",
		Schema: map[string]any{
			"name":       "read_file",
			"parameters": map[string]any{"type": "object"},
		},
	})
	reply, status := Handle(ring.ModuleInvocation{StageID: StageSchemaSanitize}, reqBytes)
	if status != ring.ModuleStatusOK {
		t.Fatalf("anthropic status=%v, want OK", status)
	}
	var resp SchemaSanitizeResponse
	if err := json.Unmarshal(reply, &resp); err != nil {
		t.Fatal(err)
	}
	obj := resp.Schema.(map[string]any)
	if _, hasParams := obj["parameters"]; hasParams {
		t.Fatalf("expected parameters to be renamed to input_schema: %+v", obj)
	}
	if _, hasInput := obj["input_schema"]; !hasInput {
		t.Fatalf("expected input_schema: %+v", obj)
	}

	ollamaReq, _ := json.Marshal(SchemaSanitizeRequest{
		Version:  1,
		Provider: "ollama",
		Schema: map[string]any{
			"type":                 "object",
			"additionalProperties": false,
			"x-vendor":             "drop",
			"properties": map[string]any{
				"meta": map[string]any{"type": "object"},
				"uri":  map[string]any{"type": "string", "format": "uri"},
				"item": map[string]any{"oneOf": []any{map[string]any{"type": "integer"}}},
			},
		},
	})
	reply2, st2 := Handle(ring.ModuleInvocation{StageID: StageSchemaSanitize}, ollamaReq)
	if st2 != ring.ModuleStatusOK {
		t.Fatalf("ollama status=%v, want OK", st2)
	}
	var resp2 SchemaSanitizeResponse
	if err := json.Unmarshal(reply2, &resp2); err != nil {
		t.Fatal(err)
	}
	root := resp2.Schema.(map[string]any)
	if _, exists := root["additionalProperties"]; exists {
		t.Fatalf("additionalProperties should be stripped: %+v", root)
	}
	if _, exists := root["x-vendor"]; exists {
		t.Fatalf("x-vendor should be stripped: %+v", root)
	}
	props := root["properties"].(map[string]any)
	if len(props["meta"].(map[string]any)) != 0 {
		t.Fatalf("nested bare object should become empty map: %+v", props["meta"])
	}
	if _, hasFmt := props["uri"].(map[string]any)["format"]; hasFmt {
		t.Fatalf("format should be stripped: %+v", props["uri"])
	}
	if props["item"].(map[string]any)["type"] != "integer" {
		t.Fatalf("single oneOf should unwrap: %+v", props["item"])
	}
}
