package server

import (
	"bytes"
	"encoding/json"
	"io"
	"strconv"

	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

const (
	StageOtelExport uint32 = 2
	EventOtelExport uint32 = 4096 + PrincipalRef*256 + StageOtelExport // 12802
)

type OtelAttr struct {
	Key   string `json:"k"`
	Value string `json:"v"`
}

type OtelSpan struct {
	TraceID      string     `json:"trace_id"`
	SpanID       string     `json:"span_id"`
	ParentSpanID string     `json:"parent_span_id,omitempty"`
	Name         string     `json:"name"`
	StartTimeNS  uint64     `json:"start_time_ns"`
	EndTimeNS    uint64     `json:"end_time_ns"`
	StatusCode   int        `json:"status_code"`
	Attrs        []OtelAttr `json:"attrs,omitempty"`
}

type OtelExportRequest struct {
	Version     int        `json:"version"`
	Endpoint    string     `json:"endpoint,omitempty"`
	ServiceName string     `json:"service_name"`
	Spans       []OtelSpan `json:"spans"`
}

type OtelExportResponse struct {
	Accepted    int    `json:"accepted"`
	PayloadSize int    `json:"payload_size"`
	OTLPJSON    string `json:"otlp_json,omitempty"`
}

func encodeOTLPBatch(serviceName string, spans []OtelSpan) ([]byte, error) {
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
	type otlpSpan struct {
		TraceID           string `json:"traceId"`
		SpanID            string `json:"spanId"`
		ParentSpanID      string `json:"parentSpanId,omitempty"`
		Name              string `json:"name"`
		Kind              int    `json:"kind"`
		StartTimeUnixNano string `json:"startTimeUnixNano"`
		EndTimeUnixNano   string `json:"endTimeUnixNano"`
		Status            struct {
			Code int `json:"code"`
		} `json:"status"`
		Attributes []kv `json:"attributes,omitempty"`
	}
	out := make([]otlpSpan, 0, len(spans))
	for _, s := range spans {
		sp := otlpSpan{
			TraceID:           s.TraceID,
			SpanID:            s.SpanID,
			ParentSpanID:      s.ParentSpanID,
			Name:              s.Name,
			Kind:              1,
			StartTimeUnixNano: strconv.FormatUint(s.StartTimeNS, 10),
			EndTimeUnixNano:   strconv.FormatUint(s.EndTimeNS, 10),
		}
		sp.Status.Code = s.StatusCode
		for _, a := range s.Attrs {
			sp.Attributes = append(sp.Attributes, kv{Key: a.Key, Value: attrVal{StringValue: a.Value}})
		}
		out = append(out, sp)
	}
	return json.Marshal(map[string]any{
		"resourceSpans": []map[string]any{
			{
				"resource": map[string]any{
					"attributes": []kv{{Key: "service.name", Value: attrVal{StringValue: serviceName}}},
				},
				"scopeSpans": []map[string]any{
					{"scope": map[string]any{"name": "aimee"}, "spans": out},
				},
			},
		},
	})
}

func handleOtelExport(invocation ring.ModuleInvocation, frame []byte) ([]byte, ring.ModuleStatus) {
	if invocation.Cancelled() {
		return nil, ring.ModuleStatusCancelled
	}
	var req OtelExportRequest
	dec := json.NewDecoder(bytes.NewReader(frame))
	dec.DisallowUnknownFields()
	if err := dec.Decode(&req); err != nil || dec.Decode(new(any)) != io.EOF || req.Version != 1 || len(req.Spans) > 256 {
		return nil, ring.ModuleStatusInvalidRequest
	}
	otlpBytes, err := encodeOTLPBatch(req.ServiceName, req.Spans)
	if err != nil {
		return nil, ring.ModuleStatusInternal
	}
	resp := OtelExportResponse{
		Accepted:    len(req.Spans),
		PayloadSize: len(otlpBytes),
	}
	if len(otlpBytes) <= 56*1024 {
		resp.OTLPJSON = string(otlpBytes)
	}
	out, err := json.Marshal(resp)
	if err != nil {
		return nil, ring.ModuleStatusInternal
	}
	return out, ring.ModuleStatusOK
}
