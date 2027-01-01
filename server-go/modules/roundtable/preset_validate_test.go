package roundtable

import (
	"encoding/json"
	"testing"

	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

func TestValidatePresetJSONDefaultsAndNormalization(t *testing.T) {
	t.Parallel()
	body := `{
		"name": "code-review",
		"description": "Two-seat review",
		"seats": [
			{"model": "claude-sonnet", "persona": "security"},
			{"model": ""},
			{"model": "gpt-5", "persona": "correctness"}
		],
		"chairman": "claude-opus",
		"chairman_enabled": 1,
		"aggregator": "legacy",
		"pipeline": {
			"done_bar": "zero-blocking",
			"max_passes": 3
		}
	}`
	resp := ValidatePresetJSON(body, "")
	if !resp.Valid || resp.Preset == nil || !resp.RemovedAggregator {
		t.Fatalf("resp = %#v", resp)
	}
	if resp.Preset.Name != "code-review" || len(resp.Preset.Seats) != 2 {
		t.Fatalf("preset = %#v", resp.Preset)
	}
	if !resp.Preset.ChairmanEnabled || resp.Preset.MinSuccessful != 2 || resp.Preset.Turns != "parallel" {
		t.Fatalf("defaults = %#v", resp.Preset)
	}
	if resp.Preset.Pipeline.MaxAttemptsPerPass != 2 || !resp.Preset.Pipeline.ParkedReleasesSlot {
		t.Fatalf("pipeline defaults = %#v", resp.Preset.Pipeline)
	}
}

func TestValidatePresetJSONRejections(t *testing.T) {
	t.Parallel()
	cases := []struct {
		name    string
		body    string
		urlName string
		wantErr string
	}{
		{"invalid json", "{broken", "", "invalid_json"},
		{"dotfile name", `{"name":".hidden","seats":[]}`, "", "invalid_name"},
		{"chairman enabled without chairman", `{"name":"p","seats":[{"model":"a"},{"model":"b"}],"chairman_enabled":true}`, "", "chairman_required"},
		{"single seat with discussion", `{"name":"p","seats":[{"model":"a"}],"discussion":true}`, "", "single_seat_disallowed"},
		{"single seat with chairman", `{"name":"p","seats":[{"model":"a"}],"chairman":"c"}`, "", "single_seat_disallowed"},
	}
	for _, tc := range cases {
		r := ValidatePresetJSON(tc.body, tc.urlName)
		if r.Valid || r.ErrorCode != tc.wantErr {
			t.Fatalf("%s: got %#v, want error_code=%q", tc.name, r, tc.wantErr)
		}
	}
}

func TestPresetValidateStageWireContract(t *testing.T) {
	t.Parallel()
	reqBytes, _ := json.Marshal(PresetValidateRequest{
		Version: 1,
		URLName: "solo",
		Body:    `{"seats":[{"model":"claude"}]}`,
	})
	respBytes, status := Handle(ring.ModuleInvocation{StageID: StagePresetValidate}, reqBytes)
	if status != ring.ModuleStatusOK {
		t.Fatalf("status = %v, want OK", status)
	}
	var resp PresetValidateResponse
	if err := json.Unmarshal(respBytes, &resp); err != nil {
		t.Fatal(err)
	}
	if !resp.Valid || resp.Preset == nil || resp.Preset.Name != "solo" || len(resp.Preset.Seats) != 1 {
		t.Fatalf("resp = %#v", resp)
	}
	if _, status := Handle(ring.ModuleInvocation{StageID: StagePresetValidate}, []byte(`{"version":2,"body":"{}"}`)); status != ring.ModuleStatusInvalidRequest {
		t.Fatalf("bad version status = %v", status)
	}
}
