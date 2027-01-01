package observability

import (
	"context"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
)

func TestCollapseRecorderExportsContentFreeStratifiedMetrics(t *testing.T) {
	ctx := context.Background()
	rt, err := New(ctx, Config{ServiceName: "aimee-server-test"})
	if err != nil {
		t.Fatalf("observability.New: %v", err)
	}
	defer func() { _ = rt.Shutdown(ctx) }()

	rec, err := NewCollapseRecorder(rt.Meter("response-composition"))
	if err != nil {
		t.Fatalf("NewCollapseRecorder: %v", err)
	}
	rec.Record(ctx, CollapseMetricSample{
		BackendID:     "local-qwen-12b",
		PromptClass:   "reasoning",
		ContextBucket: "4k-16k",
		Mode:          "observe",
		BlockKind:     "thinking",
		Collapsed:     true,
		TokensSaved:   320,
		Estimated:     false,
	})
	rec.Record(ctx, CollapseMetricSample{
		BackendID:     "local-qwen-12b",
		PromptClass:   "reasoning",
		ContextBucket: "4k-16k",
		Mode:          "observe",
		BlockKind:     "thinking",
		Collapsed:     false,
		TokensSaved:   0,
		Estimated:     false,
	})

	req := httptest.NewRequest(http.MethodGet, "/metrics", nil)
	rr := httptest.NewRecorder()
	rt.MetricsHandler().ServeHTTP(rr, req)
	if rr.Code != http.StatusOK {
		t.Fatalf("metrics handler returned %d", rr.Code)
	}
	body := rr.Body.String()
	for _, want := range []string{
		"aimee_repetition_collapse_turns",
		"aimee_repetition_collapse_events",
		"aimee_repetition_collapse_tokens_saved",
		`backend_id="local-qwen-12b"`,
		`prompt_class="reasoning"`,
		`context_bucket="4k-16k"`,
	} {
		if !strings.Contains(body, want) {
			t.Fatalf("metrics output missing %q:\n%s", want, body)
		}
	}
}
