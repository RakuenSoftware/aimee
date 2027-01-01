package translation

import (
	"encoding/json"
	"fmt"
	"strings"
)

type anthropicWireCacheControl struct {
	Type string `json:"type"`
}

func (cc *anthropicWireCacheControl) kind() string {
	if cc == nil {
		return ""
	}
	return cc.Type
}

type anthropicWireSource struct {
	Type      string `json:"type"`
	MediaType string `json:"media_type"`
	Data      string `json:"data"`
	URL       string `json:"url"`
}

type anthropicWireBlock struct {
	Type         string                     `json:"type"`
	Text         string                     `json:"text"`
	Thinking     string                     `json:"thinking"`
	Signature    string                     `json:"signature"`
	ID           string                     `json:"id"`
	Name         string                     `json:"name"`
	Input        json.RawMessage            `json:"input"`
	ToolUseID    string                     `json:"tool_use_id"`
	Content      json.RawMessage            `json:"content"`
	IsError      bool                       `json:"is_error"`
	CacheControl *anthropicWireCacheControl `json:"cache_control"`
	Source       *anthropicWireSource       `json:"source"`
}

func (b *anthropicWireBlock) toIR() IRBlock {
	cc := b.CacheControl.kind()
	switch b.Type {
	case "text":
		return IRBlock{Type: BlockText, Text: b.Text, CacheControl: cc}
	case "thinking":
		return IRBlock{Type: BlockThinking, Text: b.Thinking, ThinkingSignature: b.Signature, CacheControl: cc}
	case "tool_use":
		return IRBlock{
			Type:         BlockToolUse,
			ToolID:       b.ID,
			ToolName:     b.Name,
			ToolInput:    ensureJSONObject(b.Input),
			CacheControl: cc,
		}
	case "tool_result":
		return IRBlock{
			Type:         BlockToolResult,
			ToolID:       b.ToolUseID,
			ToolResult:   b.Content,
			ToolIsError:  b.IsError,
			CacheControl: cc,
		}
	case "image":
		blk := IRBlock{Type: BlockImage, CacheControl: cc}
		if b.Source != nil {
			blk.MediaType = b.Source.MediaType
			if b.Source.Data != "" {
				blk.MediaRef = b.Source.Data
			} else {
				blk.MediaRef = b.Source.URL
			}
		}
		return blk
	case "document":
		blk := IRBlock{Type: BlockDocument, CacheControl: cc}
		if b.Source != nil {
			blk.MediaType = b.Source.MediaType
			if b.Source.Data != "" {
				blk.MediaRef = b.Source.Data
			} else {
				blk.MediaRef = b.Source.URL
			}
		}
		return blk
	default:
		return IRBlock{Type: BlockUnknown}
	}
}

func parseAnthropicBlocks(raw json.RawMessage) []IRBlock {
	var wire []anthropicWireBlock
	if err := json.Unmarshal(raw, &wire); err != nil {
		return nil
	}
	blocks := make([]IRBlock, len(wire))
	for i := range wire {
		blocks[i] = wire[i].toIR()
	}
	return blocks
}

// ParseAnthropicRequest decodes an Anthropic Messages API request into canonical IR.
func ParseAnthropicRequest(raw json.RawMessage) (IRRequest, error) {
	var in struct {
		Model    string          `json:"model"`
		System   json.RawMessage `json:"system"`
		Messages []struct {
			Role    string          `json:"role"`
			Content json.RawMessage `json:"content"`
		} `json:"messages"`
		Tools []struct {
			Name         string                     `json:"name"`
			Description  string                     `json:"description"`
			InputSchema  json.RawMessage            `json:"input_schema"`
			CacheControl *anthropicWireCacheControl `json:"cache_control"`
		} `json:"tools"`
		ToolChoice    json.RawMessage `json:"tool_choice"`
		MaxTokens     *int            `json:"max_tokens"`
		Temperature   *float64        `json:"temperature"`
		TopP          *float64        `json:"top_p"`
		TopK          *int            `json:"top_k"`
		Stream        bool            `json:"stream"`
		StopSequences []string        `json:"stop_sequences"`
		Metadata      json.RawMessage `json:"metadata"`
		ServiceTier   string          `json:"service_tier"`
		Thinking      json.RawMessage `json:"thinking"`
	}
	if err := json.Unmarshal(raw, &in); err != nil {
		return IRRequest{}, fmt.Errorf("parse anthropic request: %w", err)
	}
	out := IRRequest{
		Model:         in.Model,
		ToolChoice:    in.ToolChoice,
		MaxTokens:     in.MaxTokens,
		Temperature:   in.Temperature,
		TopP:          in.TopP,
		TopK:          in.TopK,
		Stream:        in.Stream,
		StopSequences: in.StopSequences,
		Metadata:      in.Metadata,
		ServiceTier:   in.ServiceTier,
		Thinking:      in.Thinking,
		Frontend:      WireAnthropic,
	}
	switch jsonFirstTokenByte(in.System) {
	case '"':
		var sysStr string
		if err := json.Unmarshal(in.System, &sysStr); err == nil && sysStr != "" {
			out.System = []IRBlock{{Type: BlockText, Text: sysStr}}
		}
	case '[':
		out.System = parseAnthropicBlocks(in.System)
	}
	if len(in.Messages) > 0 {
		out.Messages = make([]IRMessage, 0, len(in.Messages))
	}
	for _, m := range in.Messages {
		if m.Role == "" {
			continue
		}
		msg := IRMessage{Role: m.Role}
		switch jsonFirstTokenByte(m.Content) {
		case '"':
			var text string
			if err := json.Unmarshal(m.Content, &text); err == nil {
				msg.Blocks = []IRBlock{{Type: BlockText, Text: text}}
			}
		case '[':
			msg.Blocks = parseAnthropicBlocks(m.Content)
		}
		out.Messages = append(out.Messages, msg)
	}
	if len(in.Tools) > 0 {
		out.Tools = make([]IRTool, 0, len(in.Tools))
	}
	for _, t := range in.Tools {
		if t.Name == "" {
			continue
		}
		out.Tools = append(out.Tools, IRTool{
			Name:         t.Name,
			Description:  t.Description,
			Schema:       t.InputSchema,
			CacheControl: t.CacheControl.kind(),
		})
	}
	return out, nil
}

// BuildAnthropicRequest emits a deterministic Anthropic Messages API request from canonical IR.
// Enforces uniform cache_control prefix marking on system/tools and strips it from messages.
func BuildAnthropicRequest(ir IRRequest) ([]byte, error) {
	body := map[string]any{}
	if ir.Model != "" {
		body["model"] = ir.Model
	}
	maxTok := 4096
	if ir.MaxTokens != nil && *ir.MaxTokens > 0 {
		maxTok = *ir.MaxTokens
	}
	body["max_tokens"] = maxTok
	if ir.Temperature != nil {
		body["temperature"] = *ir.Temperature
	}
	if ir.TopP != nil {
		body["top_p"] = *ir.TopP
	}
	if ir.TopK != nil {
		body["top_k"] = *ir.TopK
	}
	if ir.Stream {
		body["stream"] = true
	}
	if len(ir.StopSequences) > 0 {
		body["stop_sequences"] = ir.StopSequences
	}
	if len(ir.Metadata) > 0 {
		body["metadata"] = ir.Metadata
	}
	if ir.ServiceTier != "" {
		body["service_tier"] = ir.ServiceTier
	}
	if len(ir.Thinking) > 0 {
		body["thinking"] = ir.Thinking
	}
	if len(ir.System) > 0 {
		sys := make([]map[string]any, 0, len(ir.System))
		for i, sb := range ir.System {
			item := map[string]any{"type": "text", "text": sb.Text}
			if sb.CacheControl != "" {
				item["cache_control"] = map[string]string{"type": sb.CacheControl}
			} else if i == len(ir.System)-1 {
				item["cache_control"] = map[string]string{"type": "ephemeral"}
			}
			sys = append(sys, item)
		}
		body["system"] = sys
	}
	msgs := make([]map[string]any, 0, len(ir.Messages))
	for _, m := range ir.Messages {
		blocks := make([]map[string]any, 0, len(m.Blocks))
		for _, b := range m.Blocks {
			switch b.Type {
			case BlockText:
				blocks = append(blocks, map[string]any{"type": "text", "text": b.Text})
			case BlockThinking:
				tb := map[string]any{"type": "thinking", "thinking": b.Text}
				if b.ThinkingSignature != "" {
					tb["signature"] = b.ThinkingSignature
				}
				blocks = append(blocks, tb)
			case BlockToolUse:
				blocks = append(blocks, map[string]any{
					"type":  "tool_use",
					"id":    b.ToolID,
					"name":  b.ToolName,
					"input": ensureJSONObject(b.ToolInput),
				})
			case BlockToolResult:
				tr := map[string]any{
					"type":        "tool_result",
					"tool_use_id": b.ToolID,
					"content":     rawResultToText(b.ToolResult),
				}
				if b.ToolIsError {
					tr["is_error"] = true
				}
				blocks = append(blocks, tr)
			case BlockImage, BlockDocument:
				srcType := "base64"
				key := "data"
				if strings.HasPrefix(b.MediaRef, "http://") || strings.HasPrefix(b.MediaRef, "https://") {
					srcType = "url"
					key = "url"
				}
				src := map[string]any{"type": srcType, key: b.MediaRef}
				if b.MediaType != "" {
					src["media_type"] = b.MediaType
				}
				blocks = append(blocks, map[string]any{"type": string(b.Type), "source": src})
			}
		}
		msgs = append(msgs, map[string]any{"role": m.Role, "content": blocks})
	}
	body["messages"] = msgs

	if len(ir.Tools) > 0 {
		tools := make([]map[string]any, 0, len(ir.Tools))
		for i, t := range ir.Tools {
			entry := map[string]any{
				"name":         t.Name,
				"input_schema": ensureJSONObject(t.Schema),
			}
			if t.Description != "" {
				entry["description"] = t.Description
			}
			if t.CacheControl != "" {
				entry["cache_control"] = map[string]string{"type": t.CacheControl}
			} else if i == len(ir.Tools)-1 {
				entry["cache_control"] = map[string]string{"type": "ephemeral"}
			}
			tools = append(tools, entry)
		}
		body["tools"] = tools
	}
	if len(ir.ToolChoice) > 0 {
		body["tool_choice"] = ir.ToolChoice
	}
	return json.Marshal(body)
}

func anthropicStopReason(raw string) StopReason {
	switch raw {
	case "end_turn":
		return StopEndTurn
	case "max_tokens":
		return StopMaxTokens
	case "tool_use":
		return StopToolUse
	case "stop_sequence":
		return StopStopSequence
	case "refusal":
		return StopContentFilter
	default:
		return StopUnknown
	}
}

func toAnthropicStopReason(sr StopReason, raw string) string {
	switch sr {
	case StopEndTurn:
		return "end_turn"
	case StopMaxTokens:
		return "max_tokens"
	case StopToolUse:
		return "tool_use"
	case StopStopSequence:
		return "stop_sequence"
	case StopContentFilter:
		return "refusal"
	default:
		if raw != "" {
			return raw
		}
		return "end_turn"
	}
}

// ParseAnthropicResponse decodes an Anthropic Messages API response into canonical IR.
func ParseAnthropicResponse(raw json.RawMessage) (IRResponse, error) {
	var in struct {
		ID         string               `json:"id"`
		Model      string               `json:"model"`
		Role       string               `json:"role"`
		Content    []anthropicWireBlock `json:"content"`
		StopReason string               `json:"stop_reason"`
		Usage      struct {
			InputTokens              int64 `json:"input_tokens"`
			OutputTokens             int64 `json:"output_tokens"`
			CacheReadInputTokens     int64 `json:"cache_read_input_tokens"`
			CacheCreationInputTokens int64 `json:"cache_creation_input_tokens"`
		} `json:"usage"`
	}
	if err := json.Unmarshal(raw, &in); err != nil {
		return IRResponse{}, fmt.Errorf("parse anthropic response: %w", err)
	}
	role := in.Role
	if role == "" {
		role = "assistant"
	}
	resp := IRResponse{
		ID:            in.ID,
		Model:         in.Model,
		Role:          role,
		StopReason:    anthropicStopReason(in.StopReason),
		RawStopReason: in.StopReason,
		Usage: IRUsage{
			InputTokens:  in.Usage.InputTokens,
			OutputTokens: in.Usage.OutputTokens,
			CacheRead:    in.Usage.CacheReadInputTokens,
			CacheWrite:   in.Usage.CacheCreationInputTokens,
		},
	}
	if len(in.Content) > 0 {
		resp.Content = make([]IRBlock, len(in.Content))
		for i := range in.Content {
			resp.Content[i] = in.Content[i].toIR()
		}
	}
	return resp, nil
}

// RenderAnthropicResponse renders a canonical IRResponse as an Anthropic Messages API payload.
func RenderAnthropicResponse(ir IRResponse) ([]byte, error) {
	content := make([]map[string]any, 0, len(ir.Content))
	for _, b := range ir.Content {
		switch b.Type {
		case BlockText:
			content = append(content, map[string]any{"type": "text", "text": b.Text})
		case BlockThinking:
			tb := map[string]any{"type": "thinking", "thinking": b.Text}
			if b.ThinkingSignature != "" {
				tb["signature"] = b.ThinkingSignature
			}
			content = append(content, tb)
		case BlockToolUse:
			content = append(content, map[string]any{
				"type":  "tool_use",
				"id":    b.ToolID,
				"name":  b.ToolName,
				"input": ensureJSONObject(b.ToolInput),
			})
		}
	}
	role := ir.Role
	if role == "" {
		role = "assistant"
	}
	out := map[string]any{
		"id":          ir.ID,
		"type":        "message",
		"role":        role,
		"model":       ir.Model,
		"content":     content,
		"stop_reason": toAnthropicStopReason(ir.StopReason, ir.RawStopReason),
		"usage": map[string]int64{
			"input_tokens":                ir.Usage.InputTokens,
			"output_tokens":               ir.Usage.OutputTokens,
			"cache_read_input_tokens":     ir.Usage.CacheRead,
			"cache_creation_input_tokens": ir.Usage.CacheWrite,
		},
	}
	return json.Marshal(out)
}

// AnthropicStreamEventToDeltas translates one Anthropic SSE event into canonical IRDeltas.
func AnthropicStreamEventToDeltas(eventType string, payload json.RawMessage) ([]IRDelta, error) {
	switch eventType {
	case "message_start":
		return []IRDelta{{Type: DeltaTurnStart}}, nil
	case "content_block_start":
		var in struct {
			Index        int `json:"index"`
			ContentBlock struct {
				Type string `json:"type"`
				ID   string `json:"id"`
				Name string `json:"name"`
			} `json:"content_block"`
		}
		if err := json.Unmarshal(payload, &in); err != nil {
			return nil, err
		}
		kind := BlockText
		switch in.ContentBlock.Type {
		case "tool_use":
			kind = BlockToolUse
		case "thinking":
			kind = BlockThinking
		}
		return []IRDelta{{
			Type:     DeltaBlockStart,
			BlockID:  in.Index,
			Kind:     kind,
			ToolID:   in.ContentBlock.ID,
			ToolName: in.ContentBlock.Name,
		}}, nil
	case "content_block_delta":
		var in struct {
			Index int `json:"index"`
			Delta struct {
				Type        string `json:"type"`
				Text        string `json:"text"`
				Thinking    string `json:"thinking"`
				PartialJSON string `json:"partial_json"`
			} `json:"delta"`
		}
		if err := json.Unmarshal(payload, &in); err != nil {
			return nil, err
		}
		switch in.Delta.Type {
		case "text_delta":
			return []IRDelta{{Type: DeltaBlockDelta, BlockID: in.Index, Kind: BlockText, TextDelta: in.Delta.Text}}, nil
		case "thinking_delta":
			return []IRDelta{{Type: DeltaBlockDelta, BlockID: in.Index, Kind: BlockThinking, TextDelta: in.Delta.Thinking}}, nil
		case "input_json_delta":
			return []IRDelta{{Type: DeltaBlockDelta, BlockID: in.Index, Kind: BlockToolUse, ToolArgsDelta: in.Delta.PartialJSON}}, nil
		default:
			return nil, nil
		}
	case "content_block_stop":
		var in struct {
			Index int `json:"index"`
		}
		if err := json.Unmarshal(payload, &in); err != nil {
			return nil, err
		}
		return []IRDelta{{Type: DeltaBlockStop, BlockID: in.Index}}, nil
	case "message_delta":
		var in struct {
			Delta struct {
				StopReason string `json:"stop_reason"`
			} `json:"delta"`
			Usage *struct {
				OutputTokens int64 `json:"output_tokens"`
			} `json:"usage"`
		}
		if err := json.Unmarshal(payload, &in); err != nil {
			return nil, err
		}
		d := IRDelta{
			Type:       DeltaTurnStop,
			StopReason: anthropicStopReason(in.Delta.StopReason),
		}
		if in.Usage != nil {
			d.Usage = &IRUsage{OutputTokens: in.Usage.OutputTokens}
		}
		return []IRDelta{d}, nil
	case "error":
		var in struct {
			Error struct {
				Message string `json:"message"`
			} `json:"error"`
		}
		_ = json.Unmarshal(payload, &in)
		return []IRDelta{{Type: DeltaError, ErrorMessage: in.Error.Message}}, nil
	default:
		return nil, nil
	}
}
