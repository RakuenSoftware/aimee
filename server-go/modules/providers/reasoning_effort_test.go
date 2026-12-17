package providers

import (
	"context"
	"testing"
)

func TestModelSetReasoningEffort(t *testing.T) {
	t.Parallel()
	m, _, _ := manager(t)
	call(t, m, "model.add", object{"args": []string{"qwen4", "--provider", "openai", "--model", "qwen4-unbound-iq6r", "--endpoint", "http://127.0.0.1:8001/v1", "--effort", "xhigh"}})

	listed := call(t, m, "model.list", object{})
	models := rows(listed, "agents")
	if len(models) != 1 || str(models[0], "reasoning_effort") != "xhigh" {
		t.Fatalf("expected reasoning_effort=xhigh after model.add, got %#v", models)
	}

	call(t, m, "model.set", object{"args": []string{"qwen4", "--effort", "low"}})
	listed = call(t, m, "model.list", object{})
	if str(rows(listed, "agents")[0], "reasoning_effort") != "low" {
		t.Fatalf("expected reasoning_effort=low after model.set, got %#v", rows(listed, "agents"))
	}

	call(t, m, "model.set", object{"args": []string{"qwen4", "--effort", "default"}})
	listed = call(t, m, "model.list", object{})
	if _, ok := rows(listed, "agents")[0]["reasoning_effort"]; ok {
		t.Fatalf("expected reasoning_effort cleared on --effort default, got %#v", rows(listed, "agents"))
	}

	if _, err := m.Manage(context.Background(), Request{
		Operation: "model.set",
		Arguments: object{"args": []string{"qwen4", "--effort", "turbo"}},
		Actor:     "webuser:test",
	}); err == nil {
		t.Fatal("expected invalid effort to be rejected")
	}
}
