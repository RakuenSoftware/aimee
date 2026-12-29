package delegates

import (
	"context"
	"encoding/json"
	"os"
	"path/filepath"
	"testing"
	"time"

	delegatecontract "github.com/RakuenSoftware/aimee/server-go/delegate"
	canonical "github.com/RakuenSoftware/aimee/server-go/ir"
)

type stubHTTPTransport struct {
	lastURL  string
	lastBody []byte
	status   int
	resp     string
	err      error
}

func (s *stubHTTPTransport) PostJSON(_ context.Context, targetURL string, _ map[string]string, body []byte, _ time.Duration) (int, []byte, error) {
	s.lastURL = targetURL
	s.lastBody = append([]byte(nil), body...)
	return s.status, []byte(s.resp), s.err
}

type stubAuthHTTPTransport struct {
	stubHTTPTransport
	lastAccount  string
	lastAuthMode string
	lastSecret   string
}

func (s *stubAuthHTTPTransport) PostJSONWithCredential(_ context.Context, targetURL, account, authMode string, secret []byte, _ map[string]string, body []byte, _ time.Duration) (int, []byte, error) {
	s.lastURL = targetURL
	s.lastAccount = account
	s.lastAuthMode = authMode
	s.lastSecret = string(secret)
	s.lastBody = append([]byte(nil), body...)
	return s.status, []byte(s.resp), s.err
}

func testCanonicalInput(prompt string) *canonical.Request {
	return &canonical.Request{
		Version:     1,
		SourceWire:  "unspecified",
		CachePolicy: "native",
		Messages: []canonical.Message{{
			Role:          "user",
			ContentScalar: true,
			Blocks:        []canonical.Block{{Type: "text", Text: &prompt}},
		}},
		Tools:      []canonical.Tool{},
		Stops:      []string{},
		ToolChoice: canonical.ToolChoice{Mode: "none"},
	}
}

func TestRegistryExecutorRunsCheapHTTPSecondaryAndMeasuresCost(t *testing.T) {
	home := t.TempDir()
	registry := map[string]any{
		"default_agent": "expensive-cli",
		"models": []map[string]any{
			{
				"name": "expensive-cli", "model": "claude-opus", "cli_kind": "claude",
				"cli_cmd": "/bin/true", "roles": []string{"review"}, "cost_tier": 3,
				"price_in_per_mtok": 15.0, "price_out_per_mtok": 75.0,
			},
			{
				"name": "cheap-http", "model": "qwen2.5-7b", "backend": "openai",
				"endpoint": "http://127.0.0.1:11434/v1", "roles": []string{"review"},
				"cost_tier": 1, "price_in_per_mtok": 0.2, "price_out_per_mtok": 0.6,
			},
		},
	}
	body, _ := json.Marshal(registry)
	if err := os.WriteFile(filepath.Join(home, "models.json"), body, 0o600); err != nil {
		t.Fatal(err)
	}
	exec, err := NewRegistryExecutor(home)
	if err != nil {
		t.Fatal(err)
	}
	transport := &stubHTTPTransport{
		status: 200,
		resp:   `{"choices":[{"message":{"content":"LGTM: no blockers found"}}],"usage":{"prompt_tokens":1000,"completion_tokens":500}}`,
	}
	exec.SetHTTPTransport(transport)

	res := exec.Execute(t.Context(), delegatecontract.Invocation{
		Version: delegatecontract.WireVersion,
		Role:    "review",
		Persona: "reviewer",
		Input:   testCanonicalInput("review this diff"),
		Tools:   false,
	})
	if res.Status != "done" || res.Agent != "cheap-http" {
		t.Fatalf("result = %+v, want done via cheap-http", res)
	}
	if err := delegatecontract.AdmitResult(&res); err != nil {
		t.Fatalf("AdmitResult failed: %v", err)
	}
	if transport.lastURL != "http://127.0.0.1:11434/v1/chat/completions" {
		t.Fatalf("target URL = %q", transport.lastURL)
	}
	if !res.CostKnown || res.CostUSD <= 0 {
		t.Fatalf("expected measured cost, got CostKnown=%v CostUSD=%v", res.CostKnown, res.CostUSD)
	}
	wantCost := (1000.0*0.2 + 500.0*0.6) / 1e6
	if res.CostUSD < wantCost-1e-9 || res.CostUSD > wantCost+1e-9 {
		t.Fatalf("CostUSD = %v, want %v", res.CostUSD, wantCost)
	}
}

func TestRegistryExecutorSealsAPIKeyForHTTPDelegates(t *testing.T) {
	t.Setenv("TEST_CHEAP_API_KEY", "sk-secret-123")
	home := t.TempDir()
	registry := map[string]any{
		"models": []map[string]any{
			{
				"name": "cheap-api", "model": "deepseek-chat", "backend": "openai",
				"endpoint": "https://api.example.com/v1", "api_key_env": "TEST_CHEAP_API_KEY",
				"auth_mode": "bearer", "roles": []string{"review"}, "cost_tier": 1,
				"price_in_per_mtok": 0.14, "price_out_per_mtok": 0.28,
			},
		},
	}
	body, _ := json.Marshal(registry)
	if err := os.WriteFile(filepath.Join(home, "models.json"), body, 0o600); err != nil {
		t.Fatal(err)
	}
	exec, err := NewRegistryExecutor(home)
	if err != nil {
		t.Fatal(err)
	}
	transport := &stubAuthHTTPTransport{
		stubHTTPTransport: stubHTTPTransport{
			status: 200,
			resp:   `{"choices":[{"message":{"content":"Approved"}}],"usage":{"prompt_tokens":100,"completion_tokens":50}}`,
		},
	}
	exec.SetHTTPTransport(transport)

	res := exec.Execute(t.Context(), delegatecontract.Invocation{
		Version: delegatecontract.WireVersion,
		Role:    "review",
		Persona: "reviewer",
		Input:   testCanonicalInput("check patch"),
		Tools:   false,
	})
	if res.Status != "done" || transport.lastAccount != "cheap-api" || transport.lastAuthMode != "bearer" || transport.lastSecret != "sk-secret-123" {
		t.Fatalf("unexpected auth exec: res=%+v account=%q mode=%q secret=%q", res, transport.lastAccount, transport.lastAuthMode, transport.lastSecret)
	}
	if err := delegatecontract.AdmitResult(&res); err != nil {
		t.Fatalf("AdmitResult failed: %v", err)
	}
}
