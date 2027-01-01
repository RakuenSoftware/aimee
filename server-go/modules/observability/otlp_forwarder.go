package observability

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"regexp"
	"strings"
	"sync"
	"sync/atomic"
	"time"
)

// OTLPTransport abstracts outbound HTTP/OTLP delivery so the observability
// module stays free of direct network transport (module-egress boundary).
// Callers supply an egress-owned transport implementation.
type OTLPTransport interface {
	Post(ctx context.Context, url string, headers map[string]string, body []byte) (statusCode int, err error)
}

// ForwarderConfig configures bounded OTLP/HTTP export with redaction, sampling,
// retry, and explicit drop accounting (P9 residual).
type ForwarderConfig struct {
	Endpoint           string
	AuthorityHeader    string
	QueueCapacity      int
	BatchSize          int
	FlushInterval      time.Duration
	MaxRetries         int
	RetryBackoff       time.Duration
	TraceSampleRate    float64 // 0.0..1.0; <=0 uses default 1.0 unless ExplicitlyZeroSample is true
	ExplicitZeroSample bool
	Transport          OTLPTransport
}

// TelemetryIdentity carries tenant and trace correlation across forwarding hops.
type TelemetryIdentity struct {
	TenantID  string `json:"tenant_id"`
	TraceID   string `json:"trace_id"`
	SpanID    string `json:"span_id,omitempty"`
	RequestID string `json:"request_id,omitempty"`
}

// IRStageSample records latency, token, error, and fallback metrics for one IR stage.
type IRStageSample struct {
	Identity         TelemetryIdentity `json:"identity"`
	Stage            string            `json:"stage"`
	BackendID        string            `json:"backend_id"`
	LatencyMs        float64           `json:"latency_ms"`
	PromptTokens     int64             `json:"prompt_tokens"`
	CompletionTokens int64             `json:"completion_tokens"`
	ErrorClass       string            `json:"error_class,omitempty"`
	FallbackUsed     bool              `json:"fallback_used"`
	Timestamp        time.Time         `json:"timestamp"`
}

// OTLPSpan represents a forwarded trace span.
type OTLPSpan struct {
	Identity   TelemetryIdentity `json:"identity"`
	Name       string            `json:"name"`
	StartTime  time.Time         `json:"start_time"`
	EndTime    time.Time         `json:"end_time"`
	Status     string            `json:"status"`
	Attributes map[string]string `json:"attributes,omitempty"`
}

// OTLPLogRecord represents a forwarded structured log record.
type OTLPLogRecord struct {
	Identity   TelemetryIdentity `json:"identity"`
	Severity   string            `json:"severity"`
	Body       string            `json:"body"`
	Timestamp  time.Time         `json:"timestamp"`
	Attributes map[string]string `json:"attributes,omitempty"`
}

// DropSnapshot reports dropped telemetry events by signal and reason
// (`aimee.telemetry.dropped`).
type DropSnapshot struct {
	MetricsQueueFull int64 `json:"metrics_queue_full"`
	TracesQueueFull  int64 `json:"traces_queue_full"`
	LogsQueueFull    int64 `json:"logs_queue_full"`
	TracesSampledOut int64 `json:"traces_sampled_out"`
	ExportFailed     int64 `json:"export_failed"`
	ExportSucceeded  int64 `json:"export_succeeded"`
}

var (
	secretBearerRE = regexp.MustCompile(`(?i)\b(bearer\s+)[A-Za-z0-9._\-]{8,}`)
	secretKeyRE    = regexp.MustCompile(`(?i)\b(sk-[A-Za-z0-9]{8,}|ghp_[A-Za-z0-9]{8,}|AKIA[0-9A-Z]{16})`)
	secretKVRE     = regexp.MustCompile(`(?i)\b(api[_-]?key|password|secret|token)\s*[:=]\s*[^\s,;"]+`)
)

// RedactTelemetryText removes credentials and secret tokens before any telemetry
// payload leaves the process boundary.
func RedactTelemetryText(in string) string {
	out := secretBearerRE.ReplaceAllString(in, "${1}[REDACTED]")
	out = secretKeyRE.ReplaceAllString(out, "[REDACTED_KEY]")
	out = secretKVRE.ReplaceAllString(out, "${1}=[REDACTED]")
	return out
}

func redactAttrs(attrs map[string]string) map[string]string {
	if len(attrs) == 0 {
		return nil
	}
	out := make(map[string]string, len(attrs))
	for k, v := range attrs {
		lk := strings.ToLower(k)
		if strings.Contains(lk, "secret") || strings.Contains(lk, "token") ||
			strings.Contains(lk, "password") || strings.Contains(lk, "authorization") ||
			strings.Contains(lk, "api_key") || strings.Contains(lk, "apikey") {
			out[k] = "[REDACTED]"
			continue
		}
		out[k] = RedactTelemetryText(v)
	}
	return out
}

// OTLPForwarder exports metrics (including IR-stage metrics), traces, and logs
// to a configured OTLP/HTTP authority via an egress-owned OTLPTransport with
// bounded queues, redaction, sampling, retry, and explicit drop accounting.
type OTLPForwarder struct {
	cfg ForwarderConfig

	metricsCh chan IRStageSample
	tracesCh  chan OTLPSpan
	logsCh    chan OTLPLogRecord

	metricsQueueFull atomic.Int64
	tracesQueueFull  atomic.Int64
	logsQueueFull    atomic.Int64
	tracesSampledOut atomic.Int64
	exportFailed     atomic.Int64
	exportSucceeded  atomic.Int64

	mu       sync.Mutex
	irTotals map[string]*irStageAggregate
	stopCh   chan struct{}
	wg       sync.WaitGroup
	stopped  atomic.Bool
}

type irStageAggregate struct {
	Count            int64   `json:"count"`
	Errors           int64   `json:"errors"`
	Fallbacks        int64   `json:"fallbacks"`
	PromptTokens     int64   `json:"prompt_tokens"`
	CompletionTokens int64   `json:"completion_tokens"`
	TotalLatencyMs   float64 `json:"total_latency_ms"`
}

func NewOTLPForwarder(cfg ForwarderConfig) *OTLPForwarder {
	if cfg.QueueCapacity <= 0 {
		cfg.QueueCapacity = 128
	}
	if cfg.BatchSize <= 0 {
		cfg.BatchSize = 32
	}
	if cfg.FlushInterval <= 0 {
		cfg.FlushInterval = 250 * time.Millisecond
	}
	if cfg.MaxRetries < 0 {
		cfg.MaxRetries = 0
	}
	if cfg.RetryBackoff <= 0 {
		cfg.RetryBackoff = 10 * time.Millisecond
	}
	if cfg.TraceSampleRate <= 0 && !cfg.ExplicitZeroSample {
		cfg.TraceSampleRate = 1.0
	}
	if cfg.TraceSampleRate > 1.0 {
		cfg.TraceSampleRate = 1.0
	}
	cfg.Endpoint = strings.TrimRight(cfg.Endpoint, "/")

	return &OTLPForwarder{
		cfg:       cfg,
		metricsCh: make(chan IRStageSample, cfg.QueueCapacity),
		tracesCh:  make(chan OTLPSpan, cfg.QueueCapacity),
		logsCh:    make(chan OTLPLogRecord, cfg.QueueCapacity),
		irTotals:  make(map[string]*irStageAggregate),
		stopCh:    make(chan struct{}),
	}
}

// Start launches the background bounded exporter loop.
func (f *OTLPForwarder) Start() {
	f.wg.Add(1)
	go func() {
		defer f.wg.Done()
		ticker := time.NewTicker(f.cfg.FlushInterval)
		defer ticker.Stop()
		for {
			select {
			case <-ticker.C:
				_ = f.Flush(context.Background())
			case <-f.stopCh:
				_ = f.Flush(context.Background())
				return
			}
		}
	}()
}

// Close stops the background loop and attempts one final bounded flush.
func (f *OTLPForwarder) Close() {
	if f.stopped.CompareAndSwap(false, true) {
		close(f.stopCh)
	}
	f.wg.Wait()
}

// RecordIRStage enqueues an IR stage metric non-blockingly and updates local
// aggregates. Drops on a full queue are accounted in aimee.telemetry.dropped.
func (f *OTLPForwarder) RecordIRStage(s IRStageSample) bool {
	if s.Timestamp.IsZero() {
		s.Timestamp = time.Now().UTC()
	}
	s.ErrorClass = RedactTelemetryText(s.ErrorClass)

	f.mu.Lock()
	key := s.Stage + "|" + s.BackendID
	agg := f.irTotals[key]
	if agg == nil {
		agg = &irStageAggregate{}
		f.irTotals[key] = agg
	}
	agg.Count++
	if s.ErrorClass != "" {
		agg.Errors++
	}
	if s.FallbackUsed {
		agg.Fallbacks++
	}
	agg.PromptTokens += s.PromptTokens
	agg.CompletionTokens += s.CompletionTokens
	agg.TotalLatencyMs += s.LatencyMs
	f.mu.Unlock()

	select {
	case f.metricsCh <- s:
		return true
	default:
		f.metricsQueueFull.Add(1)
		return false
	}
}

func deterministicKeep(traceID string, rate float64) bool {
	if rate >= 1.0 {
		return true
	}
	if rate <= 0.0 {
		return false
	}
	var h uint32 = 2166136261
	for i := 0; i < len(traceID); i++ {
		h ^= uint32(traceID[i])
		h *= 16777619
	}
	bucket := float64(h%10000) / 10000.0
	return bucket < rate
}

// EnqueueSpan applies deterministic sampling and redaction, then enqueues the
// span non-blockingly.
func (f *OTLPForwarder) EnqueueSpan(sp OTLPSpan) bool {
	if !deterministicKeep(sp.Identity.TraceID+sp.Name, f.cfg.TraceSampleRate) {
		f.tracesSampledOut.Add(1)
		return false
	}
	sp.Attributes = redactAttrs(sp.Attributes)
	select {
	case f.tracesCh <- sp:
		return true
	default:
		f.tracesQueueFull.Add(1)
		return false
	}
}

// EnqueueLog redacts message body and attributes, then enqueues non-blockingly.
func (f *OTLPForwarder) EnqueueLog(rec OTLPLogRecord) bool {
	if rec.Timestamp.IsZero() {
		rec.Timestamp = time.Now().UTC()
	}
	rec.Body = RedactTelemetryText(rec.Body)
	rec.Attributes = redactAttrs(rec.Attributes)
	select {
	case f.logsCh <- rec:
		return true
	default:
		f.logsQueueFull.Add(1)
		return false
	}
}

// Drops returns current drop and export accounting counters.
func (f *OTLPForwarder) Drops() DropSnapshot {
	return DropSnapshot{
		MetricsQueueFull: f.metricsQueueFull.Load(),
		TracesQueueFull:  f.tracesQueueFull.Load(),
		LogsQueueFull:    f.logsQueueFull.Load(),
		TracesSampledOut: f.tracesSampledOut.Load(),
		ExportFailed:     f.exportFailed.Load(),
		ExportSucceeded:  f.exportSucceeded.Load(),
	}
}

// Flush drains currently queued metrics, traces, and logs in bounded batches to
// the OTLP/HTTP endpoints (`/v1/metrics`, `/v1/traces`, `/v1/logs`).
func (f *OTLPForwarder) Flush(ctx context.Context) error {
	var firstErr error
	if err := f.flushMetrics(ctx); err != nil && firstErr == nil {
		firstErr = err
	}
	if err := f.flushTraces(ctx); err != nil && firstErr == nil {
		firstErr = err
	}
	if err := f.flushLogs(ctx); err != nil && firstErr == nil {
		firstErr = err
	}
	return firstErr
}

func (f *OTLPForwarder) flushMetrics(ctx context.Context) error {
	batch := make([]IRStageSample, 0, f.cfg.BatchSize)
	for len(batch) < f.cfg.BatchSize {
		select {
		case item := <-f.metricsCh:
			batch = append(batch, item)
		default:
			goto send
		}
	}
send:
	if len(batch) == 0 {
		return nil
	}
	payload := map[string]any{
		"resourceMetrics": []map[string]any{
			{
				"resource": map[string]any{
					"attributes": []map[string]any{
						{"key": "service.name", "value": map[string]string{"stringValue": "aimee-server"}},
						{"key": "tenant.id", "value": map[string]string{"stringValue": batch[0].Identity.TenantID}},
					},
				},
				"irStageSamples": batch,
				"dropped":        f.Drops(),
			},
		},
	}
	return f.postWithRetry(ctx, "/v1/metrics", batch[0].Identity, payload, int64(len(batch)))
}

func (f *OTLPForwarder) flushTraces(ctx context.Context) error {
	batch := make([]OTLPSpan, 0, f.cfg.BatchSize)
	for len(batch) < f.cfg.BatchSize {
		select {
		case item := <-f.tracesCh:
			batch = append(batch, item)
		default:
			goto send
		}
	}
send:
	if len(batch) == 0 {
		return nil
	}
	payload := map[string]any{
		"resourceSpans": []map[string]any{
			{
				"resource": map[string]any{
					"attributes": []map[string]any{
						{"key": "service.name", "value": map[string]string{"stringValue": "aimee-server"}},
						{"key": "tenant.id", "value": map[string]string{"stringValue": batch[0].Identity.TenantID}},
					},
				},
				"spans": batch,
			},
		},
	}
	return f.postWithRetry(ctx, "/v1/traces", batch[0].Identity, payload, int64(len(batch)))
}

func (f *OTLPForwarder) flushLogs(ctx context.Context) error {
	batch := make([]OTLPLogRecord, 0, f.cfg.BatchSize)
	for len(batch) < f.cfg.BatchSize {
		select {
		case item := <-f.logsCh:
			batch = append(batch, item)
		default:
			goto send
		}
	}
send:
	if len(batch) == 0 {
		return nil
	}
	payload := map[string]any{
		"resourceLogs": []map[string]any{
			{
				"resource": map[string]any{
					"attributes": []map[string]any{
						{"key": "service.name", "value": map[string]string{"stringValue": "aimee-server"}},
						{"key": "tenant.id", "value": map[string]string{"stringValue": batch[0].Identity.TenantID}},
					},
				},
				"logRecords": batch,
			},
		},
	}
	return f.postWithRetry(ctx, "/v1/logs", batch[0].Identity, payload, int64(len(batch)))
}

func (f *OTLPForwarder) postWithRetry(ctx context.Context, path string, id TelemetryIdentity, payload any, count int64) error {
	if f.cfg.Endpoint == "" || f.cfg.Transport == nil {
		f.exportFailed.Add(count)
		return errors.New("observability: OTLP endpoint and transport are required")
	}
	raw, err := json.Marshal(payload)
	if err != nil {
		f.exportFailed.Add(count)
		return err
	}
	headers := map[string]string{"Content-Type": "application/json"}
	if id.TenantID != "" {
		headers["X-Aimee-Tenant-ID"] = id.TenantID
	}
	if id.TraceID != "" {
		headers["X-Aimee-Trace-ID"] = id.TraceID
	}
	if f.cfg.AuthorityHeader != "" {
		headers["X-Aimee-Telemetry-Authority"] = f.cfg.AuthorityHeader
	}

	var lastErr error
	attempts := f.cfg.MaxRetries + 1
	for attempt := 0; attempt < attempts; attempt++ {
		if attempt > 0 {
			backoff := f.cfg.RetryBackoff * time.Duration(1<<(attempt-1))
			select {
			case <-ctx.Done():
				f.exportFailed.Add(count)
				return ctx.Err()
			case <-time.After(backoff):
			}
		}
		status, err := f.cfg.Transport.Post(ctx, f.cfg.Endpoint+path, headers, raw)
		if err != nil {
			lastErr = err
			continue
		}
		if status >= 200 && status < 300 {
			f.exportSucceeded.Add(count)
			return nil
		}
		lastErr = fmt.Errorf("otlp %s returned HTTP %d", path, status)
		if status >= 400 && status < 500 && status != 429 {
			break // non-retryable client error
		}
	}
	f.exportFailed.Add(count)
	return lastErr
}
