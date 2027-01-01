package providers

import (
	"errors"
	"math"
	"strings"
	"testing"
)

func TestBedrockInvokeModelAllSupportedFamiliesAndStreaming(t *testing.T) {
	cases := []struct {
		modelID      string
		wantFamily   BedrockFamily
		rawResp      string
		rawChunk     string
		wantText     string
		wantFinish   string
		wantInTok    int64
		wantOutTok   int64
		wantToolCall string
	}{
		{
			modelID:      "anthropic.claude-3-5-sonnet-20241022-v2:0",
			wantFamily:   BedrockFamilyAnthropic,
			rawResp:      `{"content":[{"type":"text","text":"calling tool"},{"type":"tool_use","id":"tu_1","name":"find_symbol","input":{"name":"main"}}],"stop_reason":"tool_use","usage":{"input_tokens":120,"output_tokens":35}}`,
			rawChunk:     `{"type":"content_block_delta","delta":{"text":"hel","stop_reason":"end_turn"}}`,
			wantText:     "calling tool",
			wantFinish:   "tool_use",
			wantInTok:    120,
			wantOutTok:   35,
			wantToolCall: "find_symbol",
		},
		{
			modelID:    "meta.llama3-70b-instruct-v1:0",
			wantFamily: BedrockFamilyLlama3,
			rawResp:    `{"generation":"llama answer","prompt_token_count":50,"generation_token_count":12,"stop_reason":"stop"}`,
			rawChunk:   `{"generation":"tok","stop_reason":"length"}`,
			wantText:   "llama answer",
			wantFinish: "stop",
			wantInTok:  50,
			wantOutTok: 12,
		},
		{
			modelID:    "mistral.mistral-large-2407-v1:0",
			wantFamily: BedrockFamilyMistral,
			rawResp:    `{"outputs":[{"text":"mistral reply","stop_reason":"length"}],"prompt_tokens":80,"completion_tokens":40}`,
			rawChunk:   `{"outputs":[{"text":"chunk","stop_reason":"stop"}]}`,
			wantText:   "mistral reply",
			wantFinish: "length",
			wantInTok:  80,
			wantOutTok: 40,
		},
		{
			modelID:    "amazon.titan-text-premier-v1:0",
			wantFamily: BedrockFamilyTitan,
			rawResp:    `{"inputTextTokenCount":30,"results":[{"outputText":"titan out","tokenCount":15,"completionReason":"FINISH"}]}`,
			rawChunk:   `{"outputText":"part","completionReason":"CONTENT_FILTERED"}`,
			wantText:   "titan out",
			wantFinish: "stop",
			wantInTok:  30,
			wantOutTok: 15,
		},
	}

	temp := 0.2
	for _, tc := range cases {
		fam, body, err := EncodeInvokeModelRequest(CanonicalIRRequest{
			ModelID:     tc.modelID,
			System:      "be concise",
			Messages:    []IRChatMessage{{Role: "user", Content: "hi"}},
			MaxTokens:   256,
			Temperature: &temp,
		})
		if err != nil || fam != tc.wantFamily || len(body) == 0 {
			t.Fatalf("%s encode failed: fam=%s err=%v", tc.modelID, fam, err)
		}
		resp, err := DecodeInvokeModelResponse(fam, []byte(tc.rawResp))
		if err != nil {
			t.Fatalf("%s decode failed: %v", tc.modelID, err)
		}
		if resp.Text != tc.wantText || resp.FinishReason != tc.wantFinish ||
			resp.Usage.InputTokens != tc.wantInTok || resp.Usage.OutputTokens != tc.wantOutTok {
			t.Fatalf("%s mismatch: %+v", tc.modelID, resp)
		}
		if tc.wantToolCall != "" && (len(resp.ToolCalls) != 1 || resp.ToolCalls[0].Name != tc.wantToolCall) {
			t.Fatalf("%s missing tool call: %+v", tc.modelID, resp.ToolCalls)
		}
		delta, err := DecodeInvokeModelStreamChunk(fam, []byte(tc.rawChunk))
		if err != nil || delta.TextDelta == "" || delta.FinishReason == "" {
			t.Fatalf("%s stream chunk failed: %+v err=%v", tc.modelID, delta, err)
		}
	}

	// Unsupported family is refused rather than falsely claimed.
	if _, _, err := EncodeInvokeModelRequest(CanonicalIRRequest{ModelID: "untested.vendor-x"}); !errors.Is(err, ErrUnsupportedBedrockFamily) {
		t.Fatalf("expected ErrUnsupportedBedrockFamily, got %v", err)
	}
	if len(BedrockSupportMatrix()) != 4 {
		t.Fatalf("expected 4 parity-backed families in matrix, got %d", len(BedrockSupportMatrix()))
	}
}

func TestBedrockPricingRefreshAndUnknownFailSafe(t *testing.T) {
	cat := NewDefaultPricingCatalog()
	cost, err := cat.EstimateCost("anthropic.claude-3-5-sonnet-20241022-v2:0", IRUsage{
		InputTokens:  1_000_000,
		OutputTokens: 1_000_000,
	})
	if err != nil || math.Abs(cost-18.00) > 1e-9 {
		t.Fatalf("expected $18.00, got %v err=%v", cost, err)
	}

	// Unknown model fails closed rather than silently returning $0.
	if _, err := cat.EstimateCost("unknown.model-v99", IRUsage{InputTokens: 1000}); !errors.Is(err, ErrUnknownModelPrice) {
		t.Fatalf("expected ErrUnknownModelPrice, got %v", err)
	}

	// Refresh adds/updates pricing authoritatively.
	cat.Refresh([]ModelPriceEntry{{ModelID: "unknown.model-v99", InputPerMillion: 1.0, OutputPerMillion: 2.0, Source: "refresh"}})
	cost2, err := cat.EstimateCost("unknown.model-v99", IRUsage{InputTokens: 500_000, OutputTokens: 500_000})
	if err != nil || math.Abs(cost2-1.5) > 1e-9 {
		t.Fatalf("expected $1.50 after refresh, got %v err=%v", cost2, err)
	}

	// AWS error normalization.
	e := NormalizeBedrockError("ThrottlingException", "slow down")
	if e.Kind != "rate_limit" || !e.Retryable || !strings.Contains(e.Error(), "slow down") {
		t.Fatalf("unexpected normalized error: %+v", e)
	}
}
