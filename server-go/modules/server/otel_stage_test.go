package server

import (
	"encoding/json"
	"testing"

	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

func TestHandleOtelExportStage(t *testing.T) {
	reqBytes, _ := json.Marshal(OtelExportRequest{
		Version:     1,
		Endpoint:    "http://127.0.0.1:4318",
		ServiceName: "aimee-server",
		Spans: []OtelSpan{
			{
				TraceID:     "0123456789abcdef0123456789abcdef",
				SpanID:      "0123456789abcdef",
				Name:        "turn",
				StartTimeNS: 100,
				EndTimeNS:   200,
				StatusCode:  1,
				Attrs:       []OtelAttr{{Key: "msg", Value: `quote "here"`}},
			},
		},
	})
	reply, status := handleOtelExport(ring.ModuleInvocation{StageID: StageOtelExport}, reqBytes)
	if status != ring.ModuleStatusOK {
		t.Fatalf("status = %d, want OK", status)
	}
	var resp OtelExportResponse
	if err := json.Unmarshal(reply, &resp); err != nil {
		t.Fatal(err)
	}
	if resp.Accepted != 1 || resp.PayloadSize <= 0 || resp.OTLPJSON == "" {
		t.Fatalf("resp = %+v", resp)
	}
	var parsed map[string]any
	if err := json.Unmarshal([]byte(resp.OTLPJSON), &parsed); err != nil {
		t.Fatalf("invalid OTLPJSON: %v", err)
	}
}
