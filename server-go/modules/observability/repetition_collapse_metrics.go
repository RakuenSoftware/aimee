package observability

import (
	"context"
	"fmt"
	"strings"

	"go.opentelemetry.io/otel/attribute"
	"go.opentelemetry.io/otel/metric"
)

// CollapseMetricSample carries strictly content-free repetition-collapse
// telemetry stratified by backend, prompt class, and context bucket.
type CollapseMetricSample struct {
	BackendID     string
	PromptClass   string
	ContextBucket string
	Mode          string
	BlockKind     string
	Collapsed     bool
	TokensSaved   int64
	Estimated     bool
}

// CollapseRecorder exports content-free per-backend collapse-rate and
// counterfactual tokens-saved metrics via OpenTelemetry / Prometheus.
type CollapseRecorder struct {
	turns       metric.Int64Counter
	events      metric.Int64Counter
	tokensSaved metric.Int64Counter
}

// NewCollapseRecorder registers bounded-cardinality collapse instruments on the
// provided Meter.
func NewCollapseRecorder(meter metric.Meter) (*CollapseRecorder, error) {
	turns, err := meter.Int64Counter(
		"aimee.repetition_collapse.turns",
		metric.WithDescription("Total served turns evaluated by the repetition-collapse guardrail"),
	)
	if err != nil {
		return nil, fmt.Errorf("repetition_collapse.turns counter: %w", err)
	}
	events, err := meter.Int64Counter(
		"aimee.repetition_collapse.events",
		metric.WithDescription("Detected repetition-collapse events"),
	)
	if err != nil {
		return nil, fmt.Errorf("repetition_collapse.events counter: %w", err)
	}
	tokensSaved, err := meter.Int64Counter(
		"aimee.repetition_collapse.tokens_saved",
		metric.WithDescription("Observed or estimated tokens saved by repetition-collapse intervention"),
	)
	if err != nil {
		return nil, fmt.Errorf("repetition_collapse.tokens_saved counter: %w", err)
	}
	return &CollapseRecorder{turns: turns, events: events, tokensSaved: tokensSaved}, nil
}

func boundedLabel(raw, fallback string) string {
	v := strings.TrimSpace(raw)
	if v == "" {
		return fallback
	}
	if len(v) > 64 {
		return v[:64]
	}
	return v
}

// Record emits one content-free turn observation.
func (r *CollapseRecorder) Record(ctx context.Context, s CollapseMetricSample) {
	if r == nil {
		return
	}
	attrs := metric.WithAttributes(
		attribute.String("backend_id", boundedLabel(s.BackendID, "unknown")),
		attribute.String("prompt_class", boundedLabel(s.PromptClass, "unknown")),
		attribute.String("context_bucket", boundedLabel(s.ContextBucket, "unknown")),
		attribute.String("mode", boundedLabel(s.Mode, "off")),
		attribute.String("block_kind", boundedLabel(s.BlockKind, "text")),
		attribute.Bool("estimated", s.Estimated),
	)
	r.turns.Add(ctx, 1, attrs)
	if s.Collapsed {
		r.events.Add(ctx, 1, attrs)
	}
	if s.TokensSaved > 0 {
		r.tokensSaved.Add(ctx, s.TokensSaved, attrs)
	}
}
