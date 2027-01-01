package translation

import (
	"encoding/json"
	"fmt"
)

// ConverseStopReason maps AWS Bedrock Converse stopReason values to canonical StopReason.
func ConverseStopReason(raw string) StopReason {
	switch raw {
	case "end_turn":
		return StopEndTurn
	case "max_tokens":
		return StopMaxTokens
	case "tool_use":
		return StopToolUse
	case "stop_sequence":
		return StopStopSequence
	case "guardrail_intervened", "content_filtered":
		return StopContentFilter
	default:
		return StopUnknown
	}
}

// BuildBedrockConverseRequest emits an AWS Bedrock Converse request JSON from canonical IR.
func BuildBedrockConverseRequest(ir IRRequest) ([]byte, error) {
	body := map[string]any{}
	if len(ir.System) > 0 {
		sys := make([]map[string]any, 0, len(ir.System))
		for _, sb := range ir.System {
			if sb.Text != "" {
				sys = append(sys, map[string]any{"text": sb.Text})
			}
		}
		if len(sys) > 0 {
			body["system"] = sys
		}
	}

	msgs := make([]map[string]any, 0, len(ir.Messages))
	for _, m := range ir.Messages {
		content := make([]map[string]any, 0, len(m.Blocks))
		for _, b := range m.Blocks {
			switch b.Type {
			case BlockText:
				if b.Text != "" {
					content = append(content, map[string]any{"text": b.Text})
				}
			case BlockToolUse:
				content = append(content, map[string]any{
					"toolUse": map[string]any{
						"toolUseId": b.ToolID,
						"name":      b.ToolName,
						"input":     ensureJSONObject(b.ToolInput),
					},
				})
			case BlockToolResult:
				status := "success"
				if b.ToolIsError {
					status = "error"
				}
				content = append(content, map[string]any{
					"toolResult": map[string]any{
						"toolUseId": b.ToolID,
						"status":    status,
						"content":   []map[string]any{{"text": rawResultToText(b.ToolResult)}},
					},
				})
			case BlockThinking:
				rc := map[string]any{"text": b.Text}
				if b.ThinkingSignature != "" {
					rc["signature"] = b.ThinkingSignature
				}
				content = append(content, map[string]any{
					"reasoningContent": map[string]any{"reasoningText": rc},
				})
			}
		}
		msgs = append(msgs, map[string]any{"role": m.Role, "content": content})
	}
	body["messages"] = msgs

	inf := map[string]any{}
	if ir.MaxTokens != nil && *ir.MaxTokens > 0 {
		inf["maxTokens"] = *ir.MaxTokens
	}
	if ir.Temperature != nil {
		inf["temperature"] = *ir.Temperature
	}
	if ir.TopP != nil {
		inf["topP"] = *ir.TopP
	}
	if len(ir.StopSequences) > 0 {
		inf["stopSequences"] = ir.StopSequences
	}
	if len(inf) > 0 {
		body["inferenceConfig"] = inf
	}

	if len(ir.Tools) > 0 {
		tools := make([]map[string]any, 0, len(ir.Tools))
		for _, t := range ir.Tools {
			spec := map[string]any{
				"name":        t.Name,
				"inputSchema": map[string]any{"json": ensureJSONObject(t.Schema)},
			}
			if t.Description != "" {
				spec["description"] = t.Description
			}
			tools = append(tools, map[string]any{"toolSpec": spec})
		}
		body["toolConfig"] = map[string]any{"tools": tools}
	}
	return json.Marshal(body)
}

// ParseBedrockConverseResponse decodes a Bedrock Converse response payload into canonical IR.
func ParseBedrockConverseResponse(raw json.RawMessage) (IRResponse, error) {
	var in struct {
		StopReason string `json:"stopReason"`
		Output     struct {
			Message struct {
				Role    string `json:"role"`
				Content []struct {
					Text    *string `json:"text"`
					ToolUse *struct {
						ToolUseID string          `json:"toolUseId"`
						Name      string          `json:"name"`
						Input     json.RawMessage `json:"input"`
					} `json:"toolUse"`
					ReasoningContent *struct {
						ReasoningText *struct {
							Text      string `json:"text"`
							Signature string `json:"signature"`
						} `json:"reasoningText"`
					} `json:"reasoningContent"`
				} `json:"content"`
			} `json:"message"`
		} `json:"output"`
		Usage struct {
			InputTokens           int64 `json:"inputTokens"`
			OutputTokens          int64 `json:"outputTokens"`
			CacheReadInputTokens  int64 `json:"cacheReadInputTokens"`
			CacheWriteInputTokens int64 `json:"cacheWriteInputTokens"`
		} `json:"usage"`
	}
	if err := json.Unmarshal(raw, &in); err != nil {
		return IRResponse{}, fmt.Errorf("parse bedrock converse response: %w", err)
	}
	role := in.Output.Message.Role
	if role == "" {
		role = "assistant"
	}
	resp := IRResponse{
		Role:          role,
		StopReason:    ConverseStopReason(in.StopReason),
		RawStopReason: in.StopReason,
		Usage: IRUsage{
			InputTokens:  in.Usage.InputTokens,
			OutputTokens: in.Usage.OutputTokens,
			CacheRead:    in.Usage.CacheReadInputTokens,
			CacheWrite:   in.Usage.CacheWriteInputTokens,
		},
	}
	if len(in.Output.Message.Content) > 0 {
		resp.Content = make([]IRBlock, 0, len(in.Output.Message.Content))
	}
	for _, blk := range in.Output.Message.Content {
		if blk.Text != nil {
			resp.Content = append(resp.Content, IRBlock{Type: BlockText, Text: *blk.Text})
		}
		if blk.ToolUse != nil {
			resp.Content = append(resp.Content, IRBlock{
				Type:      BlockToolUse,
				ToolID:    blk.ToolUse.ToolUseID,
				ToolName:  blk.ToolUse.Name,
				ToolInput: ensureJSONObject(blk.ToolUse.Input),
			})
		}
		if blk.ReasoningContent != nil && blk.ReasoningContent.ReasoningText != nil {
			resp.Content = append(resp.Content, IRBlock{
				Type:              BlockThinking,
				Text:              blk.ReasoningContent.ReasoningText.Text,
				ThinkingSignature: blk.ReasoningContent.ReasoningText.Signature,
			})
		}
	}
	return resp, nil
}

// ConverseStreamState tracks block kinds during Bedrock Converse streaming.
type ConverseStreamState struct {
	BlockKinds map[int]BlockType `json:"block_kinds,omitempty"`
}

// BedrockStreamEventToDeltas converts one Bedrock Converse stream event into canonical IRDeltas.
func BedrockStreamEventToDeltas(eventType string, payload json.RawMessage, st *ConverseStreamState) ([]IRDelta, error) {
	if st == nil {
		st = &ConverseStreamState{}
	}
	if st.BlockKinds == nil {
		st.BlockKinds = map[int]BlockType{}
	}
	switch eventType {
	case "messageStart":
		return []IRDelta{{Type: DeltaTurnStart}}, nil
	case "contentBlockStart":
		var in struct {
			ContentBlockIndex int `json:"contentBlockIndex"`
			Start             struct {
				ToolUse *struct {
					ToolUseID string `json:"toolUseId"`
					Name      string `json:"name"`
				} `json:"toolUse"`
			} `json:"start"`
		}
		if err := json.Unmarshal(payload, &in); err != nil {
			return nil, err
		}
		if in.Start.ToolUse != nil {
			st.BlockKinds[in.ContentBlockIndex] = BlockToolUse
			return []IRDelta{{
				Type:     DeltaBlockStart,
				BlockID:  in.ContentBlockIndex,
				Kind:     BlockToolUse,
				ToolID:   in.Start.ToolUse.ToolUseID,
				ToolName: in.Start.ToolUse.Name,
			}}, nil
		}
		st.BlockKinds[in.ContentBlockIndex] = BlockText
		return []IRDelta{{Type: DeltaBlockStart, BlockID: in.ContentBlockIndex, Kind: BlockText}}, nil
	case "contentBlockDelta":
		var in struct {
			ContentBlockIndex int `json:"contentBlockIndex"`
			Delta             struct {
				Text    *string `json:"text"`
				ToolUse *struct {
					Input string `json:"input"`
				} `json:"toolUse"`
				ReasoningContent *struct {
					Text string `json:"text"`
				} `json:"reasoningContent"`
			} `json:"delta"`
		}
		if err := json.Unmarshal(payload, &in); err != nil {
			return nil, err
		}
		if in.Delta.ToolUse != nil {
			return []IRDelta{{
				Type:          DeltaBlockDelta,
				BlockID:       in.ContentBlockIndex,
				Kind:          BlockToolUse,
				ToolArgsDelta: in.Delta.ToolUse.Input,
			}}, nil
		}
		if in.Delta.ReasoningContent != nil && in.Delta.ReasoningContent.Text != "" {
			return []IRDelta{{
				Type:      DeltaBlockDelta,
				BlockID:   in.ContentBlockIndex,
				Kind:      BlockThinking,
				TextDelta: in.Delta.ReasoningContent.Text,
			}}, nil
		}
		if in.Delta.Text != nil {
			return []IRDelta{{
				Type:      DeltaBlockDelta,
				BlockID:   in.ContentBlockIndex,
				Kind:      BlockText,
				TextDelta: *in.Delta.Text,
			}}, nil
		}
		return nil, nil
	case "contentBlockStop":
		var in struct {
			ContentBlockIndex int `json:"contentBlockIndex"`
		}
		if err := json.Unmarshal(payload, &in); err != nil {
			return nil, err
		}
		delete(st.BlockKinds, in.ContentBlockIndex)
		return []IRDelta{{Type: DeltaBlockStop, BlockID: in.ContentBlockIndex}}, nil
	case "messageStop":
		var in struct {
			StopReason string `json:"stopReason"`
		}
		if err := json.Unmarshal(payload, &in); err != nil {
			return nil, err
		}
		return []IRDelta{{Type: DeltaTurnStop, StopReason: ConverseStopReason(in.StopReason)}}, nil
	default:
		return nil, nil
	}
}
