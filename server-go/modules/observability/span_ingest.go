package observability

import (
	"encoding/json"
	"fmt"
	"strconv"
)

// SpanAttr is a single string attribute attached to an ingested span.
type SpanAttr struct {
	Key   string `json:"k"`
	Value string `json:"v"`
}

// IngestSpan is the wire representation of a C/Go span exported through the
// observability boundary.
type IngestSpan struct {
	TraceID      string     `json:"trace_id"`
	SpanID       string     `json:"span_id"`
	ParentSpanID string     `json:"parent_span_id,omitempty"`
	Name         string     `json:"name"`
	StartTimeNS  uint64     `json:"start_time_ns"`
	EndTimeNS    uint64     `json:"end_time_ns"`
	StatusCode   int        `json:"status_code"`
	Attrs        []SpanAttr `json:"attrs,omitempty"`
}

// EncodeOTLPTraceJSON encodes a batch of spans into a valid OTLP/HTTP JSON
// ExportTraceServiceRequest payload using encoding/json (properly escaping all
// keys, values, and span names).
func EncodeOTLPTraceJSON(serviceName string, spans []IngestSpan) ([]byte, error) {
	if serviceName == "" {
		serviceName = "aimee"
	}
	type attrVal struct {
		StringValue string `json:"stringValue"`
	}
	type kv struct {
		Key   string  `json:"key"`
		Value attrVal `json:"value"`
	}
	type status struct {
		Code int `json:"code"`
	}
	type otlpSpan struct {
		TraceID           string `json:"traceId"`
		SpanID            string `json:"spanId"`
		ParentSpanID      string `json:"parentSpanId,omitempty"`
		Name              string `json:"name"`
		Kind              int    `json:"kind"`
		StartTimeUnixNano string `json:"startTimeUnixNano"`
		EndTimeUnixNano   string `json:"endTimeUnixNano"`
		Status            status `json:"status"`
		Attributes        []kv   `json:"attributes,omitempty"`
	}
	outSpans := make([]otlpSpan, 0, len(spans))
	for _, s := range spans {
		if s.TraceID == "" || s.SpanID == "" || s.Name == "" {
			return nil, fmt.Errorf("span requires trace_id, span_id, and name")
		}
		attrs := make([]kv, 0, len(s.Attrs))
		for _, a := range s.Attrs {
			attrs = append(attrs, kv{Key: a.Key, Value: attrVal{StringValue: a.Value}})
		}
		outSpans = append(outSpans, otlpSpan{
			TraceID:           s.TraceID,
			SpanID:            s.SpanID,
			ParentSpanID:      s.ParentSpanID,
			Name:              s.Name,
			Kind:              1,
			StartTimeUnixNano: strconv.FormatUint(s.StartTimeNS, 10),
			EndTimeUnixNano:   strconv.FormatUint(s.EndTimeNS, 10),
			Status:            status{Code: s.StatusCode},
			Attributes:        attrs,
		})
	}
	envelope := map[string]any{
		"resourceSpans": []map[string]any{
			{
				"resource": map[string]any{
					"attributes": []kv{
						{Key: "service.name", Value: attrVal{StringValue: serviceName}},
					},
				},
				"scopeSpans": []map[string]any{
					{
						"scope": map[string]any{"name": "aimee"},
						"spans": outSpans,
					},
				},
			},
		},
	}
	return json.Marshal(envelope)
}
