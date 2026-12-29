package observability

import (
	"encoding/json"
	"strings"
	"testing"
)

func TestEncodeOTLPTraceJSONEscapesAttributes(t *testing.T) {
	raw, err := EncodeOTLPTraceJSON("aimee-server", []IngestSpan{
		{
			TraceID:     "0123456789abcdef0123456789abcdef",
			SpanID:      "0123456789abcdef",
			Name:        `tool "bash"`,
			StartTimeNS: 1000,
			EndTimeNS:   2000,
			StatusCode:  1,
			Attrs: []SpanAttr{
				{Key: "tool.args", Value: "{\"cmd\":\"echo hi\\n\"}"},
			},
		},
	})
	if err != nil {
		t.Fatalf("EncodeOTLPTraceJSON: %v", err)
	}
	var parsed map[string]any
	if err := json.Unmarshal(raw, &parsed); err != nil {
		t.Fatalf("output is not valid JSON: %v (raw=%s)", err, raw)
	}
	if !strings.Contains(string(raw), `"aimee-server"`) || !strings.Contains(string(raw), `\"bash\"`) {
		t.Fatalf("unexpected encoded payload: %s", raw)
	}
}
