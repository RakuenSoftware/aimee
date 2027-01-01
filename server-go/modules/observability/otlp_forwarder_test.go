package observability

import (
	"bytes"
	"context"
	"io"
	"net/http"
	"net/http/httptest"
	"strings"
	"sync"
	"sync/atomic"
	"testing"
	"time"
)

type testHTTPTransport struct{ client *http.Client }

func (t testHTTPTransport) Post(ctx context.Context, url string, headers map[string]string, body []byte) (int, error) {
	req, err := http.NewRequestWithContext(ctx, http.MethodPost, url, bytes.NewReader(body))
	if err != nil {
		return 0, err
	}
	for k, v := range headers {
		req.Header.Set(k, v)
	}
	resp, err := t.client.Do(req)
	if err != nil {
		return 0, err
	}
	defer func() { _ = resp.Body.Close() }()
	return resp.StatusCode, nil
}

func TestOTLPForwarderEndToEndRedactionAndIdentity(t *testing.T) {
	var mu sync.Mutex
	received := map[string]string{}
	headers := map[string]http.Header{}

	collector := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		body, _ := io.ReadAll(r.Body)
		mu.Lock()
		received[r.URL.Path] = string(body)
		headers[r.URL.Path] = r.Header.Clone()
		mu.Unlock()
		w.WriteHeader(http.StatusOK)
	}))
	defer collector.Close()

	fwd := NewOTLPForwarder(ForwarderConfig{
		Endpoint:        collector.URL,
		AuthorityHeader: "kb-authority",
		QueueCapacity:   16,
		BatchSize:       8,
		MaxRetries:      1,
		TraceSampleRate: 1.0,
		Transport:       testHTTPTransport{client: collector.Client()},
	})

	id := TelemetryIdentity{TenantID: "tenant-alpha", TraceID: "trace-99", SpanID: "span-1", RequestID: "req-7"}
	if !fwd.RecordIRStage(IRStageSample{
		Identity:         id,
		Stage:            "response_composition",
		BackendID:        "anthropic-primary",
		LatencyMs:        42.5,
		PromptTokens:     1200,
		CompletionTokens: 350,
		FallbackUsed:     true,
	}) {
		t.Fatal("failed to enqueue metric")
	}
	if !fwd.EnqueueSpan(OTLPSpan{
		Identity:  id,
		Name:      "ir.provider.call",
		StartTime: time.Now().Add(-50 * time.Millisecond),
		EndTime:   time.Now(),
		Status:    "ok",
		Attributes: map[string]string{
			"authorization": "Bearer supersecrettoken12345",
			"note":          "used key sk-live1234567890abcdef",
		},
	}) {
		t.Fatal("failed to enqueue span")
	}
	if !fwd.EnqueueLog(OTLPLogRecord{
		Identity: id,
		Severity: "WARN",
		Body:     "upstream error password=topsecretpass bearer abcd1234efgh5678",
	}) {
		t.Fatal("failed to enqueue log")
	}

	if err := fwd.Flush(context.Background()); err != nil {
		t.Fatalf("flush failed: %v", err)
	}

	mu.Lock()
	defer mu.Unlock()
	for _, path := range []string{"/v1/metrics", "/v1/traces", "/v1/logs"} {
		body, ok := received[path]
		if !ok {
			t.Fatalf("collector missing %s", path)
		}
		if strings.Contains(body, "supersecrettoken12345") ||
			strings.Contains(body, "sk-live1234567890abcdef") ||
			strings.Contains(body, "topsecretpass") {
			t.Fatalf("secret leaked in %s payload: %s", path, body)
		}
		if headers[path].Get("X-Aimee-Tenant-ID") != "tenant-alpha" ||
			headers[path].Get("X-Aimee-Trace-ID") != "trace-99" ||
			headers[path].Get("X-Aimee-Telemetry-Authority") != "kb-authority" {
			t.Fatalf("identity headers missing on %s: %+v", path, headers[path])
		}
	}
	drops := fwd.Drops()
	if drops.ExportSucceeded != 3 || drops.ExportFailed != 0 {
		t.Fatalf("unexpected drop snapshot: %+v", drops)
	}
}

func TestOTLPForwarderBoundedQueueDropAccountingRetryAndSampling(t *testing.T) {
	var attempts atomic.Int32
	collector := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if attempts.Add(1) == 1 {
			w.WriteHeader(http.StatusServiceUnavailable)
			return
		}
		w.WriteHeader(http.StatusOK)
	}))
	defer collector.Close()

	fwd := NewOTLPForwarder(ForwarderConfig{
		Endpoint:           collector.URL,
		QueueCapacity:      2,
		BatchSize:          4,
		MaxRetries:         2,
		RetryBackoff:       2 * time.Millisecond,
		TraceSampleRate:    0.0,
		ExplicitZeroSample: true,
		Transport:          testHTTPTransport{client: collector.Client()},
	})

	id := TelemetryIdentity{TenantID: "t1", TraceID: "tr-1"}
	if !fwd.RecordIRStage(IRStageSample{Identity: id, Stage: "s1", BackendID: "b1"}) {
		t.Fatal("first metric should enqueue")
	}
	if !fwd.RecordIRStage(IRStageSample{Identity: id, Stage: "s2", BackendID: "b1"}) {
		t.Fatal("second metric should enqueue")
	}
	if fwd.RecordIRStage(IRStageSample{Identity: id, Stage: "s3", BackendID: "b1"}) {
		t.Fatal("third metric must drop non-blockingly when queue is full")
	}
	if fwd.EnqueueSpan(OTLPSpan{Identity: id, Name: "dropped.span"}) {
		t.Fatal("span should be sampled out at rate 0.0")
	}

	if err := fwd.Flush(context.Background()); err != nil {
		t.Fatalf("expected retry to succeed, got %v", err)
	}
	drops := fwd.Drops()
	if drops.MetricsQueueFull != 1 || drops.TracesSampledOut != 1 || drops.ExportSucceeded != 2 {
		t.Fatalf("unexpected drop accounting: %+v", drops)
	}

	collector.Close()
	fwd.EnqueueLog(OTLPLogRecord{Identity: id, Severity: "ERROR", Body: "outage test"})
	if err := fwd.Flush(context.Background()); err == nil {
		t.Fatal("expected error during collector outage")
	}
	if fwd.Drops().ExportFailed != 1 {
		t.Fatalf("expected ExportFailed=1, got %+v", fwd.Drops())
	}
}
