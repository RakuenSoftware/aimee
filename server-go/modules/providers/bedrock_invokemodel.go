package providers

import (
	"encoding/json"
	"errors"
	"fmt"
	"strings"
	"sync"
	"time"
)

// BedrockFamily enumerates non-Converse Bedrock InvokeModel payload families
// that have parity-tested canonical IR adapters.
type BedrockFamily string

const (
	BedrockFamilyAnthropic BedrockFamily = "anthropic_messages"
	BedrockFamilyLlama3    BedrockFamily = "meta_llama3"
	BedrockFamilyMistral   BedrockFamily = "mistral_instruct"
	BedrockFamilyTitan     BedrockFamily = "amazon_titan"
)

// CanonicalIRRequest is the provider-neutral request normalized into native
// InvokeModel family payloads.
type CanonicalIRRequest struct {
	ModelID     string          `json:"model_id"`
	System      string          `json:"system,omitempty"`
	Messages    []IRChatMessage `json:"messages"`
	Tools       []IRToolSpec    `json:"tools,omitempty"`
	MaxTokens   int             `json:"max_tokens"`
	Temperature *float64        `json:"temperature,omitempty"`
}

type IRChatMessage struct {
	Role    string `json:"role"`
	Content string `json:"content"`
}

type IRToolSpec struct {
	Name        string         `json:"name"`
	Description string         `json:"description,omitempty"`
	InputSchema map[string]any `json:"input_schema,omitempty"`
}

type IRToolCall struct {
	ID    string         `json:"id"`
	Name  string         `json:"name"`
	Input map[string]any `json:"input,omitempty"`
}

type IRUsage struct {
	InputTokens  int64 `json:"input_tokens"`
	OutputTokens int64 `json:"output_tokens"`
}

// CanonicalIRResponse is the normalized response across all InvokeModel families.
type CanonicalIRResponse struct {
	Family       BedrockFamily `json:"family"`
	Text         string        `json:"text"`
	ToolCalls    []IRToolCall  `json:"tool_calls,omitempty"`
	FinishReason string        `json:"finish_reason"` // stop | length | tool_use | content_filter
	Usage        IRUsage       `json:"usage"`
}

// CanonicalIRStreamDelta is one normalized streaming event chunk.
type CanonicalIRStreamDelta struct {
	TextDelta    string   `json:"text_delta,omitempty"`
	FinishReason string   `json:"finish_reason,omitempty"`
	Usage        *IRUsage `json:"usage,omitempty"`
}

// CanonicalIRError classifies provider errors into uniform IR error kinds.
type CanonicalIRError struct {
	Kind      string `json:"kind"` // rate_limit | invalid_request | timeout | auth | upstream_error
	Retryable bool   `json:"retryable"`
	Message   string `json:"message"`
}

func (e *CanonicalIRError) Error() string { return e.Kind + ": " + e.Message }

var (
	ErrUnsupportedBedrockFamily = errors.New("providers: unsupported Bedrock InvokeModel family")
	ErrUnknownModelPrice        = errors.New("providers: unknown model pricing (fail-safe refusal)")
)

// DetectBedrockFamily resolves the native InvokeModel adapter family from a
// Bedrock model identifier. Families without parity evidence are rejected.
func DetectBedrockFamily(modelID string) (BedrockFamily, error) {
	id := strings.ToLower(strings.TrimSpace(modelID))
	switch {
	case strings.HasPrefix(id, "anthropic."), strings.Contains(id, ".anthropic."):
		return BedrockFamilyAnthropic, nil
	case strings.HasPrefix(id, "meta.llama3"), strings.Contains(id, ".meta.llama3"):
		return BedrockFamilyLlama3, nil
	case strings.HasPrefix(id, "mistral."), strings.Contains(id, ".mistral."):
		return BedrockFamilyMistral, nil
	case strings.HasPrefix(id, "amazon.titan-text"):
		return BedrockFamilyTitan, nil
	default:
		return "", fmt.Errorf("%w: %q", ErrUnsupportedBedrockFamily, modelID)
	}
}

// BedrockFamilyCapability publishes the support matrix entry for one family.
type BedrockFamilyCapability struct {
	Family        BedrockFamily `json:"family"`
	Streaming     bool          `json:"streaming"`
	ToolUse       bool          `json:"tool_use"`
	ParityFixture bool          `json:"parity_fixture"`
}

// BedrockSupportMatrix lists only families backed by parity adapters and fixtures.
func BedrockSupportMatrix() []BedrockFamilyCapability {
	return []BedrockFamilyCapability{
		{Family: BedrockFamilyAnthropic, Streaming: true, ToolUse: true, ParityFixture: true},
		{Family: BedrockFamilyLlama3, Streaming: true, ToolUse: false, ParityFixture: true},
		{Family: BedrockFamilyMistral, Streaming: true, ToolUse: true, ParityFixture: true},
		{Family: BedrockFamilyTitan, Streaming: true, ToolUse: false, ParityFixture: true},
	}
}

// EncodeInvokeModelRequest serializes a CanonicalIRRequest into the family's
// native Bedrock InvokeModel JSON body.
func EncodeInvokeModelRequest(req CanonicalIRRequest) (BedrockFamily, []byte, error) {
	fam, err := DetectBedrockFamily(req.ModelID)
	if err != nil {
		return "", nil, err
	}
	maxTok := req.MaxTokens
	if maxTok <= 0 {
		maxTok = 1024
	}
	var payload map[string]any
	switch fam {
	case BedrockFamilyAnthropic:
		msgs := make([]map[string]any, 0, len(req.Messages))
		for _, m := range req.Messages {
			msgs = append(msgs, map[string]any{"role": m.Role, "content": m.Content})
		}
		payload = map[string]any{
			"anthropic_version": "bedrock-2023-05-31",
			"max_tokens":        maxTok,
			"messages":          msgs,
		}
		if req.System != "" {
			payload["system"] = req.System
		}
		if len(req.Tools) > 0 {
			payload["tools"] = req.Tools
		}
		if req.Temperature != nil {
			payload["temperature"] = *req.Temperature
		}
	case BedrockFamilyLlama3:
		var b strings.Builder
		b.WriteString("<|begin_of_text|>")
		if req.System != "" {
			b.WriteString("<|start_header_id|>system<|end_header_id|>\n")
			b.WriteString(req.System)
			b.WriteString("<|eot_id|>")
		}
		for _, m := range req.Messages {
			b.WriteString("<|start_header_id|>" + m.Role + "<|end_header_id|>\n" + m.Content + "<|eot_id|>")
		}
		b.WriteString("<|start_header_id|>assistant<|end_header_id|>\n")
		payload = map[string]any{"prompt": b.String(), "max_gen_len": maxTok}
		if req.Temperature != nil {
			payload["temperature"] = *req.Temperature
		}
	case BedrockFamilyMistral:
		var b strings.Builder
		b.WriteString("<s>")
		for _, m := range req.Messages {
			if m.Role == "user" {
				b.WriteString("[INST] " + m.Content + " [/INST]")
			} else {
				b.WriteString(" " + m.Content + "</s>")
			}
		}
		payload = map[string]any{"prompt": b.String(), "max_tokens": maxTok}
		if req.Temperature != nil {
			payload["temperature"] = *req.Temperature
		}
	case BedrockFamilyTitan:
		var b strings.Builder
		if req.System != "" {
			b.WriteString(req.System + "\n")
		}
		for _, m := range req.Messages {
			b.WriteString(m.Role + ": " + m.Content + "\n")
		}
		cfg := map[string]any{"maxTokenCount": maxTok}
		if req.Temperature != nil {
			cfg["temperature"] = *req.Temperature
		}
		payload = map[string]any{"inputText": b.String(), "textGenerationConfig": cfg}
	}
	raw, err := json.Marshal(payload)
	return fam, raw, err
}

func normalizeFinishReason(raw string) string {
	switch strings.ToLower(strings.TrimSpace(raw)) {
	case "end_turn", "stop", "stop_sequence", "finish", "eos":
		return "stop"
	case "max_tokens", "length":
		return "length"
	case "tool_use", "tool_calls":
		return "tool_use"
	case "content_filtered", "content_filter":
		return "content_filter"
	default:
		return "stop"
	}
}

// DecodeInvokeModelResponse normalizes a native family response JSON into CanonicalIRResponse.
func DecodeInvokeModelResponse(fam BedrockFamily, body []byte) (CanonicalIRResponse, error) {
	var raw map[string]any
	if err := json.Unmarshal(body, &raw); err != nil {
		return CanonicalIRResponse{}, err
	}
	out := CanonicalIRResponse{Family: fam}
	switch fam {
	case BedrockFamilyAnthropic:
		if blocks, ok := raw["content"].([]any); ok {
			var parts []string
			for _, b := range blocks {
				bm, _ := b.(map[string]any)
				switch bm["type"] {
				case "text":
					if s, ok := bm["text"].(string); ok {
						parts = append(parts, s)
					}
				case "tool_use":
					id, _ := bm["id"].(string)
					name, _ := bm["name"].(string)
					inp, _ := bm["input"].(map[string]any)
					out.ToolCalls = append(out.ToolCalls, IRToolCall{ID: id, Name: name, Input: inp})
				}
			}
			out.Text = strings.Join(parts, "")
		}
		sr, _ := raw["stop_reason"].(string)
		out.FinishReason = normalizeFinishReason(sr)
		if u, ok := raw["usage"].(map[string]any); ok {
			out.Usage.InputTokens = toInt64(u["input_tokens"])
			out.Usage.OutputTokens = toInt64(u["output_tokens"])
		}
	case BedrockFamilyLlama3:
		out.Text, _ = raw["generation"].(string)
		sr, _ := raw["stop_reason"].(string)
		out.FinishReason = normalizeFinishReason(sr)
		out.Usage.InputTokens = toInt64(raw["prompt_token_count"])
		out.Usage.OutputTokens = toInt64(raw["generation_token_count"])
	case BedrockFamilyMistral:
		if outs, ok := raw["outputs"].([]any); ok && len(outs) > 0 {
			first, _ := outs[0].(map[string]any)
			out.Text, _ = first["text"].(string)
			sr, _ := first["stop_reason"].(string)
			out.FinishReason = normalizeFinishReason(sr)
		}
		out.Usage.InputTokens = toInt64(raw["prompt_tokens"])
		out.Usage.OutputTokens = toInt64(raw["completion_tokens"])
	case BedrockFamilyTitan:
		out.Usage.InputTokens = toInt64(raw["inputTextTokenCount"])
		if results, ok := raw["results"].([]any); ok && len(results) > 0 {
			first, _ := results[0].(map[string]any)
			out.Text, _ = first["outputText"].(string)
			out.Usage.OutputTokens = toInt64(first["tokenCount"])
			sr, _ := first["completionReason"].(string)
			out.FinishReason = normalizeFinishReason(sr)
		}
	default:
		return CanonicalIRResponse{}, ErrUnsupportedBedrockFamily
	}
	return out, nil
}

// DecodeInvokeModelStreamChunk normalizes a native streaming chunk JSON into CanonicalIRStreamDelta.
func DecodeInvokeModelStreamChunk(fam BedrockFamily, chunk []byte) (CanonicalIRStreamDelta, error) {
	var raw map[string]any
	if err := json.Unmarshal(chunk, &raw); err != nil {
		return CanonicalIRStreamDelta{}, err
	}
	var d CanonicalIRStreamDelta
	switch fam {
	case BedrockFamilyAnthropic:
		if delta, ok := raw["delta"].(map[string]any); ok {
			if txt, ok := delta["text"].(string); ok {
				d.TextDelta = txt
			}
			if sr, ok := delta["stop_reason"].(string); ok && sr != "" {
				d.FinishReason = normalizeFinishReason(sr)
			}
		}
	case BedrockFamilyLlama3:
		d.TextDelta, _ = raw["generation"].(string)
		if sr, ok := raw["stop_reason"].(string); ok && sr != "" {
			d.FinishReason = normalizeFinishReason(sr)
		}
	case BedrockFamilyMistral:
		if outs, ok := raw["outputs"].([]any); ok && len(outs) > 0 {
			first, _ := outs[0].(map[string]any)
			d.TextDelta, _ = first["text"].(string)
			if sr, ok := first["stop_reason"].(string); ok && sr != "" {
				d.FinishReason = normalizeFinishReason(sr)
			}
		}
	case BedrockFamilyTitan:
		d.TextDelta, _ = raw["outputText"].(string)
		if sr, ok := raw["completionReason"].(string); ok && sr != "" {
			d.FinishReason = normalizeFinishReason(sr)
		}
	default:
		return CanonicalIRStreamDelta{}, ErrUnsupportedBedrockFamily
	}
	return d, nil
}

// NormalizeBedrockError maps AWS Bedrock error codes into CanonicalIRError.
func NormalizeBedrockError(awsCode, message string) *CanonicalIRError {
	switch awsCode {
	case "ThrottlingException", "ServiceQuotaExceededException":
		return &CanonicalIRError{Kind: "rate_limit", Retryable: true, Message: message}
	case "ValidationException":
		return &CanonicalIRError{Kind: "invalid_request", Retryable: false, Message: message}
	case "ModelTimeoutException":
		return &CanonicalIRError{Kind: "timeout", Retryable: true, Message: message}
	case "AccessDeniedException":
		return &CanonicalIRError{Kind: "auth", Retryable: false, Message: message}
	default:
		return &CanonicalIRError{Kind: "upstream_error", Retryable: true, Message: message}
	}
}

func toInt64(v any) int64 {
	if f, ok := v.(float64); ok {
		return int64(f)
	}
	return 0
}

// ModelPriceEntry stores USD per 1M tokens for authoritative cost estimation.
type ModelPriceEntry struct {
	ModelID          string  `json:"model_id"`
	InputPerMillion  float64 `json:"input_per_million"`
	OutputPerMillion float64 `json:"output_per_million"`
	Source           string  `json:"source"`
}

// PricingCatalog holds refreshable authoritative model pricing with fail-safe
// unknown-price refusal.
type PricingCatalog struct {
	mu          sync.RWMutex
	entries     map[string]ModelPriceEntry
	refreshedAt time.Time
}

func NewDefaultPricingCatalog() *PricingCatalog {
	c := &PricingCatalog{
		entries:     make(map[string]ModelPriceEntry),
		refreshedAt: time.Now().UTC(),
	}
	c.Refresh([]ModelPriceEntry{
		{ModelID: "anthropic.claude-3-5-sonnet-20241022-v2:0", InputPerMillion: 3.00, OutputPerMillion: 15.00, Source: "bedrock-catalog-v1"},
		{ModelID: "meta.llama3-70b-instruct-v1:0", InputPerMillion: 2.65, OutputPerMillion: 3.50, Source: "bedrock-catalog-v1"},
		{ModelID: "mistral.mistral-large-2407-v1:0", InputPerMillion: 2.00, OutputPerMillion: 6.00, Source: "bedrock-catalog-v1"},
		{ModelID: "amazon.titan-text-premier-v1:0", InputPerMillion: 0.50, OutputPerMillion: 1.50, Source: "bedrock-catalog-v1"},
	})
	return c
}

func (c *PricingCatalog) Refresh(entries []ModelPriceEntry) {
	c.mu.Lock()
	defer c.mu.Unlock()
	for _, e := range entries {
		if strings.TrimSpace(e.ModelID) == "" || e.InputPerMillion < 0 || e.OutputPerMillion < 0 {
			continue
		}
		c.entries[strings.ToLower(strings.TrimSpace(e.ModelID))] = e
	}
	c.refreshedAt = time.Now().UTC()
}

// EstimateCost computes authoritative USD cost or fails closed with
// ErrUnknownModelPrice so unpriced models never appear as $0.00.
func (c *PricingCatalog) EstimateCost(modelID string, usage IRUsage) (float64, error) {
	c.mu.RLock()
	entry, ok := c.entries[strings.ToLower(strings.TrimSpace(modelID))]
	c.mu.RUnlock()
	if !ok {
		return 0, fmt.Errorf("%w: %s", ErrUnknownModelPrice, modelID)
	}
	cost := (float64(usage.InputTokens)/1_000_000.0)*entry.InputPerMillion +
		(float64(usage.OutputTokens)/1_000_000.0)*entry.OutputPerMillion
	return cost, nil
}
