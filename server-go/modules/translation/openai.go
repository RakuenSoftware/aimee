package translation

import (
	"encoding/json"
	"fmt"
	"strings"
)

// OpenAIStreamState tracks active blocks while converting OpenAI Chat chunks to IRDeltas.
type OpenAIStreamState struct {
	Started   bool                 `json:"started,omitempty"`
	TextOpen  bool                 `json:"text_open,omitempty"`
	TextBlock int                  `json:"text_block,omitempty"`
	NextBlock int                  `json:"next_block,omitempty"`
	ToolSlots map[int]openAIToolSt `json:"tool_slots,omitempty"`
}

type openAIToolSt struct {
	BlockID int    `json:"block_id"`
	ID      string `json:"id"`
	Name    string `json:"name"`
}

// ParseOpenAIChatRequest decodes an OpenAI Chat Completions request into canonical IR.
func ParseOpenAIChatRequest(raw json.RawMessage) (IRRequest, error) {
	var in struct {
		Model    string `json:"model"`
		Messages []struct {
			Role       string          `json:"role"`
			Content    json.RawMessage `json:"content"`
			ToolCallID string          `json:"tool_call_id"`
			ToolCalls  []struct {
				ID       string `json:"id"`
				Function struct {
					Name      string `json:"name"`
					Arguments string `json:"arguments"`
				} `json:"function"`
			} `json:"tool_calls"`
		} `json:"messages"`
		Tools []struct {
			Function struct {
				Name        string          `json:"name"`
				Description string          `json:"description"`
				Parameters  json.RawMessage `json:"parameters"`
			} `json:"function"`
		} `json:"tools"`
		ToolChoice          json.RawMessage `json:"tool_choice"`
		MaxTokens           *int            `json:"max_tokens"`
		MaxCompletionTokens *int            `json:"max_completion_tokens"`
		Temperature         *float64        `json:"temperature"`
		TopP                *float64        `json:"top_p"`
		Stream              bool            `json:"stream"`
		Stop                json.RawMessage `json:"stop"`
	}
	if err := json.Unmarshal(raw, &in); err != nil {
		return IRRequest{}, fmt.Errorf("parse openai request: %w", err)
	}
	maxTok := in.MaxTokens
	if maxTok == nil {
		maxTok = in.MaxCompletionTokens
	}
	out := IRRequest{
		Model:       in.Model,
		ToolChoice:  in.ToolChoice,
		MaxTokens:   maxTok,
		Temperature: in.Temperature,
		TopP:        in.TopP,
		Stream:      in.Stream,
		Frontend:    WireOpenAIChat,
	}
	switch jsonFirstTokenByte(in.Stop) {
	case '"':
		var single string
		if err := json.Unmarshal(in.Stop, &single); err == nil && single != "" {
			out.StopSequences = []string{single}
		}
	case '[':
		var multi []string
		if err := json.Unmarshal(in.Stop, &multi); err == nil {
			out.StopSequences = multi
		}
	}
	if len(in.Messages) > 0 {
		out.Messages = make([]IRMessage, 0, len(in.Messages))
	}
	for _, m := range in.Messages {
		if m.Role == "" {
			continue
		}
		if m.Role == "system" || m.Role == "developer" {
			text := rawResultToText(m.Content)
			if text != "" {
				out.System = append(out.System, IRBlock{Type: BlockText, Text: text})
			}
			continue
		}
		if m.Role == "tool" {
			out.Messages = append(out.Messages, IRMessage{
				Role: "user",
				Blocks: []IRBlock{{
					Type:       BlockToolResult,
					ToolID:     m.ToolCallID,
					ToolResult: m.Content,
				}},
			})
			continue
		}
		msg := IRMessage{Role: m.Role}
		switch jsonFirstTokenByte(m.Content) {
		case '"':
			var text string
			if err := json.Unmarshal(m.Content, &text); err == nil && text != "" {
				msg.Blocks = append(msg.Blocks, IRBlock{Type: BlockText, Text: text})
			}
		case '[':
			var parts []struct {
				Type     string `json:"type"`
				Text     string `json:"text"`
				ImageURL *struct {
					URL string `json:"url"`
				} `json:"image_url"`
			}
			if err := json.Unmarshal(m.Content, &parts); err == nil {
				for _, p := range parts {
					switch p.Type {
					case "text":
						msg.Blocks = append(msg.Blocks, IRBlock{Type: BlockText, Text: p.Text})
					case "image_url":
						if p.ImageURL != nil {
							msg.Blocks = append(msg.Blocks, IRBlock{Type: BlockImage, MediaRef: p.ImageURL.URL})
						}
					}
				}
			}
		}
		for _, tc := range m.ToolCalls {
			msg.Blocks = append(msg.Blocks, IRBlock{
				Type:      BlockToolUse,
				ToolID:    tc.ID,
				ToolName:  tc.Function.Name,
				ToolInput: ensureJSONObject(json.RawMessage(tc.Function.Arguments)),
			})
		}
		out.Messages = append(out.Messages, msg)
	}
	if len(in.Tools) > 0 {
		out.Tools = make([]IRTool, 0, len(in.Tools))
	}
	for _, t := range in.Tools {
		if t.Function.Name == "" {
			continue
		}
		out.Tools = append(out.Tools, IRTool{
			Name:        t.Function.Name,
			Description: t.Function.Description,
			Schema:      t.Function.Parameters,
		})
	}
	return out, nil
}

// BuildOpenAIChatRequest emits an OpenAI Chat Completions JSON request from canonical IR.
func BuildOpenAIChatRequest(ir IRRequest) ([]byte, error) {
	body := map[string]any{}
	if ir.Model != "" {
		body["model"] = ir.Model
	}
	if ir.MaxTokens != nil && *ir.MaxTokens > 0 {
		body["max_tokens"] = *ir.MaxTokens
	}
	if ir.Temperature != nil {
		body["temperature"] = *ir.Temperature
	}
	if ir.TopP != nil {
		body["top_p"] = *ir.TopP
	}
	if ir.Stream {
		body["stream"] = true
	}
	if len(ir.StopSequences) > 0 {
		body["stop"] = ir.StopSequences
	}

	msgs := make([]map[string]any, 0, len(ir.System)+len(ir.Messages))
	if len(ir.System) > 0 {
		var parts []string
		for _, s := range ir.System {
			if s.Text != "" {
				parts = append(parts, s.Text)
			}
		}
		if len(parts) > 0 {
			msgs = append(msgs, map[string]any{
				"role":    "system",
				"content": strings.Join(parts, "\n\n"),
			})
		}
	}
	for _, m := range ir.Messages {
		var textParts []string
		var toolCalls []map[string]any
		var toolResults []IRBlock
		for _, b := range m.Blocks {
			switch b.Type {
			case BlockText:
				textParts = append(textParts, b.Text)
			case BlockToolUse:
				args := string(ensureJSONObject(b.ToolInput))
				toolCalls = append(toolCalls, map[string]any{
					"id":   b.ToolID,
					"type": "function",
					"function": map[string]any{
						"name":      b.ToolName,
						"arguments": args,
					},
				})
			case BlockToolResult:
				toolResults = append(toolResults, b)
			}
		}
		for _, tr := range toolResults {
			msgs = append(msgs, map[string]any{
				"role":         "tool",
				"tool_call_id": tr.ToolID,
				"content":      rawResultToText(tr.ToolResult),
			})
		}
		if len(textParts) > 0 || len(toolCalls) > 0 {
			entry := map[string]any{"role": m.Role}
			if len(textParts) > 0 {
				entry["content"] = strings.Join(textParts, "\n")
			} else {
				entry["content"] = nil
			}
			if len(toolCalls) > 0 {
				entry["tool_calls"] = toolCalls
			}
			msgs = append(msgs, entry)
		}
	}
	body["messages"] = msgs

	if len(ir.Tools) > 0 {
		tools := make([]map[string]any, 0, len(ir.Tools))
		for _, t := range ir.Tools {
			fn := map[string]any{
				"name":       t.Name,
				"parameters": ensureJSONObject(t.Schema),
			}
			if t.Description != "" {
				fn["description"] = t.Description
			}
			tools = append(tools, map[string]any{"type": "function", "function": fn})
		}
		body["tools"] = tools
	}
	if len(ir.ToolChoice) > 0 {
		body["tool_choice"] = ir.ToolChoice
	}
	return json.Marshal(body)
}

func openAIStopReason(raw string) StopReason {
	switch raw {
	case "stop":
		return StopEndTurn
	case "length":
		return StopMaxTokens
	case "tool_calls", "function_call":
		return StopToolUse
	case "content_filter":
		return StopContentFilter
	default:
		return StopUnknown
	}
}

func toOpenAIStopReason(sr StopReason) string {
	switch sr {
	case StopMaxTokens:
		return "length"
	case StopToolUse:
		return "tool_calls"
	case StopContentFilter:
		return "content_filter"
	default:
		return "stop"
	}
}

// splitReasoningPrefix extracts leading <think>...</think> blocks emitted by reasoning models.
func splitReasoningPrefix(text string) (thinking string, answer string) {
	trimmed := strings.TrimSpace(text)
	if !strings.HasPrefix(trimmed, "<think>") {
		return "", text
	}
	end := strings.Index(trimmed, "</think>")
	if end < 0 {
		return "", text
	}
	thinking = strings.TrimSpace(trimmed[len("<think>"):end])
	answer = strings.TrimSpace(trimmed[end+len("</think>"):])
	return thinking, answer
}

// ParseOpenAIChatResponse decodes an OpenAI Chat Completions response into canonical IR.
func ParseOpenAIChatResponse(raw json.RawMessage) (IRResponse, error) {
	var in struct {
		ID      string `json:"id"`
		Model   string `json:"model"`
		Choices []struct {
			FinishReason string `json:"finish_reason"`
			Message      struct {
				Role             string `json:"role"`
				Content          string `json:"content"`
				ReasoningContent string `json:"reasoning_content"`
				ToolCalls        []struct {
					ID       string `json:"id"`
					Function struct {
						Name      string `json:"name"`
						Arguments string `json:"arguments"`
					} `json:"function"`
				} `json:"tool_calls"`
			} `json:"message"`
		} `json:"choices"`
		Usage struct {
			PromptTokens        int64 `json:"prompt_tokens"`
			CompletionTokens    int64 `json:"completion_tokens"`
			PromptTokensDetails *struct {
				CachedTokens int64 `json:"cached_tokens"`
			} `json:"prompt_tokens_details"`
			CompletionTokensDetails *struct {
				ReasoningTokens int64 `json:"reasoning_tokens"`
			} `json:"completion_tokens_details"`
		} `json:"usage"`
	}
	if err := json.Unmarshal(raw, &in); err != nil {
		return IRResponse{}, fmt.Errorf("parse openai response: %w", err)
	}
	resp := IRResponse{
		ID:    in.ID,
		Model: in.Model,
		Role:  "assistant",
		Usage: IRUsage{
			InputTokens:  in.Usage.PromptTokens,
			OutputTokens: in.Usage.CompletionTokens,
		},
	}
	if in.Usage.PromptTokensDetails != nil {
		resp.Usage.CacheRead = in.Usage.PromptTokensDetails.CachedTokens
	}
	if in.Usage.CompletionTokensDetails != nil {
		resp.Usage.ReasoningTokens = in.Usage.CompletionTokensDetails.ReasoningTokens
	}
	if len(in.Choices) > 0 {
		ch := in.Choices[0]
		if ch.Message.Role != "" {
			resp.Role = ch.Message.Role
		}
		resp.StopReason = openAIStopReason(ch.FinishReason)
		resp.RawStopReason = ch.FinishReason
		if ch.Message.ReasoningContent != "" {
			resp.Content = append(resp.Content, IRBlock{Type: BlockThinking, Text: ch.Message.ReasoningContent})
		}
		if ch.Message.Content != "" {
			think, ans := splitReasoningPrefix(ch.Message.Content)
			if think != "" {
				resp.Content = append(resp.Content, IRBlock{Type: BlockThinking, Text: think})
			}
			if ans != "" {
				resp.Content = append(resp.Content, IRBlock{Type: BlockText, Text: ans})
			}
		}
		for _, tc := range ch.Message.ToolCalls {
			resp.Content = append(resp.Content, IRBlock{
				Type:      BlockToolUse,
				ToolID:    tc.ID,
				ToolName:  tc.Function.Name,
				ToolInput: ensureJSONObject(json.RawMessage(tc.Function.Arguments)),
			})
		}
	}
	return resp, nil
}

// RenderOpenAIChatResponse renders a canonical IRResponse as an OpenAI Chat Completions payload.
func RenderOpenAIChatResponse(ir IRResponse) ([]byte, error) {
	var textParts []string
	var toolCalls []map[string]any
	for _, b := range ir.Content {
		switch b.Type {
		case BlockText:
			textParts = append(textParts, b.Text)
		case BlockToolUse:
			toolCalls = append(toolCalls, map[string]any{
				"id":   b.ToolID,
				"type": "function",
				"function": map[string]any{
					"name":      b.ToolName,
					"arguments": string(ensureJSONObject(b.ToolInput)),
				},
			})
		}
	}
	msg := map[string]any{
		"role":    "assistant",
		"content": strings.Join(textParts, ""),
	}
	if len(toolCalls) > 0 {
		msg["tool_calls"] = toolCalls
	}
	out := map[string]any{
		"id":     ir.ID,
		"object": "chat.completion",
		"model":  ir.Model,
		"choices": []map[string]any{{
			"index":         0,
			"message":       msg,
			"finish_reason": toOpenAIStopReason(ir.StopReason),
		}},
		"usage": map[string]int64{
			"prompt_tokens":     ir.Usage.InputTokens,
			"completion_tokens": ir.Usage.OutputTokens,
			"total_tokens":      ir.Usage.InputTokens + ir.Usage.OutputTokens,
		},
	}
	return json.Marshal(out)
}

// OpenAIChunkToDeltas converts one OpenAI Chat Completions stream chunk into canonical IRDeltas.
func OpenAIChunkToDeltas(chunk json.RawMessage, st *OpenAIStreamState) ([]IRDelta, error) {
	if st == nil {
		st = &OpenAIStreamState{}
	}
	if st.ToolSlots == nil {
		st.ToolSlots = map[int]openAIToolSt{}
	}
	var in struct {
		Choices []struct {
			FinishReason string `json:"finish_reason"`
			Delta        struct {
				Content   string `json:"content"`
				ToolCalls []struct {
					Index    int    `json:"index"`
					ID       string `json:"id"`
					Function struct {
						Name      string `json:"name"`
						Arguments string `json:"arguments"`
					} `json:"function"`
				} `json:"tool_calls"`
			} `json:"delta"`
		} `json:"choices"`
		Usage *struct {
			PromptTokens     int64 `json:"prompt_tokens"`
			CompletionTokens int64 `json:"completion_tokens"`
		} `json:"usage"`
	}
	if err := json.Unmarshal(chunk, &in); err != nil {
		return nil, err
	}
	var deltas []IRDelta
	if !st.Started {
		st.Started = true
		deltas = append(deltas, IRDelta{Type: DeltaTurnStart})
	}
	if len(in.Choices) == 0 {
		return deltas, nil
	}
	ch := in.Choices[0]
	if ch.Delta.Content != "" {
		if !st.TextOpen {
			st.TextOpen = true
			st.TextBlock = st.NextBlock
			st.NextBlock++
			deltas = append(deltas, IRDelta{Type: DeltaBlockStart, BlockID: st.TextBlock, Kind: BlockText})
		}
		deltas = append(deltas, IRDelta{Type: DeltaBlockDelta, BlockID: st.TextBlock, Kind: BlockText, TextDelta: ch.Delta.Content})
	}
	for _, tc := range ch.Delta.ToolCalls {
		if st.TextOpen {
			deltas = append(deltas, IRDelta{Type: DeltaBlockStop, BlockID: st.TextBlock})
			st.TextOpen = false
		}
		slot, ok := st.ToolSlots[tc.Index]
		if !ok {
			slot = openAIToolSt{BlockID: st.NextBlock, ID: tc.ID, Name: tc.Function.Name}
			st.NextBlock++
			st.ToolSlots[tc.Index] = slot
			deltas = append(deltas, IRDelta{
				Type:     DeltaBlockStart,
				BlockID:  slot.BlockID,
				Kind:     BlockToolUse,
				ToolID:   slot.ID,
				ToolName: slot.Name,
			})
		}
		if tc.Function.Arguments != "" {
			deltas = append(deltas, IRDelta{
				Type:          DeltaBlockDelta,
				BlockID:       slot.BlockID,
				Kind:          BlockToolUse,
				ToolArgsDelta: tc.Function.Arguments,
			})
		}
	}
	if ch.FinishReason != "" {
		if st.TextOpen {
			deltas = append(deltas, IRDelta{Type: DeltaBlockStop, BlockID: st.TextBlock})
			st.TextOpen = false
		}
		for idx, slot := range st.ToolSlots {
			deltas = append(deltas, IRDelta{Type: DeltaBlockStop, BlockID: slot.BlockID})
			delete(st.ToolSlots, idx)
		}
		stop := IRDelta{Type: DeltaTurnStop, StopReason: openAIStopReason(ch.FinishReason)}
		if in.Usage != nil {
			stop.Usage = &IRUsage{InputTokens: in.Usage.PromptTokens, OutputTokens: in.Usage.CompletionTokens}
		}
		deltas = append(deltas, stop)
	}
	return deltas, nil
}
