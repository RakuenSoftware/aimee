package translation

import (
	"encoding/json"
	"fmt"
	"strings"
)

// ParseResponsesRequest decodes an OpenAI Responses API (/v1/responses) request into canonical IR.
func ParseResponsesRequest(raw json.RawMessage) (IRRequest, error) {
	var in struct {
		Model           string            `json:"model"`
		Instructions    string            `json:"instructions"`
		Input           json.RawMessage   `json:"input"`
		Tools           []json.RawMessage `json:"tools"`
		ToolChoice      json.RawMessage   `json:"tool_choice"`
		MaxOutputTokens *int              `json:"max_output_tokens"`
		Temperature     *float64          `json:"temperature"`
		TopP            *float64          `json:"top_p"`
		Stream          bool              `json:"stream"`
	}
	if err := json.Unmarshal(raw, &in); err != nil {
		return IRRequest{}, fmt.Errorf("parse responses request: %w", err)
	}
	out := IRRequest{
		Model:       in.Model,
		ToolChoice:  in.ToolChoice,
		MaxTokens:   in.MaxOutputTokens,
		Temperature: in.Temperature,
		TopP:        in.TopP,
		Stream:      in.Stream,
		Frontend:    WireResponses,
	}
	if in.Instructions != "" {
		out.System = []IRBlock{{Type: BlockText, Text: in.Instructions}}
	}
	if len(in.Input) > 0 {
		var single string
		if err := json.Unmarshal(in.Input, &single); err == nil {
			out.Messages = append(out.Messages, IRMessage{
				Role:   "user",
				Blocks: []IRBlock{{Type: BlockText, Text: single}},
			})
		} else {
			var items []json.RawMessage
			if err := json.Unmarshal(in.Input, &items); err == nil {
				for _, iraw := range items {
					var item struct {
						Type      string          `json:"type"`
						Role      string          `json:"role"`
						Content   json.RawMessage `json:"content"`
						CallID    string          `json:"call_id"`
						Name      string          `json:"name"`
						Namespace string          `json:"namespace"`
						Arguments string          `json:"arguments"`
						Output    json.RawMessage `json:"output"`
						Summary   []struct {
							Text string `json:"text"`
						} `json:"summary"`
					}
					if err := json.Unmarshal(iraw, &item); err != nil {
						continue
					}
					switch item.Type {
					case "function_call":
						out.Messages = append(out.Messages, IRMessage{
							Role: "assistant",
							Blocks: []IRBlock{{
								Type:          BlockToolUse,
								ToolID:        item.CallID,
								ToolName:      item.Name,
								ToolNamespace: item.Namespace,
								ToolInput:     ensureJSONObject(json.RawMessage(item.Arguments)),
							}},
						})
					case "function_call_output":
						out.Messages = append(out.Messages, IRMessage{
							Role: "user",
							Blocks: []IRBlock{{
								Type:       BlockToolResult,
								ToolID:     item.CallID,
								ToolResult: item.Output,
							}},
						})
					case "reasoning":
						var parts []string
						for _, s := range item.Summary {
							if s.Text != "" {
								parts = append(parts, s.Text)
							}
						}
						if len(parts) > 0 {
							out.Messages = append(out.Messages, IRMessage{
								Role:   "assistant",
								Blocks: []IRBlock{{Type: BlockThinking, Text: strings.Join(parts, "\n")}},
							})
						}
					default:
						role := item.Role
						if role == "" {
							role = "user"
						}
						if role == "system" || role == "developer" {
							if txt := rawResultToText(item.Content); txt != "" {
								out.System = append(out.System, IRBlock{Type: BlockText, Text: txt})
							}
							continue
						}
						out.Messages = append(out.Messages, IRMessage{
							Role:   role,
							Blocks: []IRBlock{{Type: BlockText, Text: rawResultToText(item.Content)}},
						})
					}
				}
			}
		}
	}
	for _, traw := range in.Tools {
		var t struct {
			Type        string          `json:"type"`
			Name        string          `json:"name"`
			Description string          `json:"description"`
			Parameters  json.RawMessage `json:"parameters"`
		}
		if err := json.Unmarshal(traw, &t); err != nil || t.Name == "" {
			continue
		}
		out.Tools = append(out.Tools, IRTool{
			Name:        t.Name,
			Description: t.Description,
			Schema:      t.Parameters,
		})
	}
	return out, nil
}

// BuildResponsesRequest emits an OpenAI Responses API (/v1/responses) request from canonical IR.
func BuildResponsesRequest(ir IRRequest) ([]byte, error) {
	body := map[string]any{}
	if ir.Model != "" {
		body["model"] = ir.Model
	}
	if len(ir.System) > 0 {
		var parts []string
		for _, s := range ir.System {
			if s.Text != "" {
				parts = append(parts, s.Text)
			}
		}
		if len(parts) > 0 {
			body["instructions"] = strings.Join(parts, "\n\n")
		}
	}
	if ir.MaxTokens != nil && *ir.MaxTokens > 0 {
		body["max_output_tokens"] = *ir.MaxTokens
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

	input := make([]map[string]any, 0, len(ir.Messages))
	for _, m := range ir.Messages {
		for _, b := range m.Blocks {
			switch b.Type {
			case BlockText:
				input = append(input, map[string]any{
					"type":    "message",
					"role":    m.Role,
					"content": b.Text,
				})
			case BlockToolUse:
				item := map[string]any{
					"type":      "function_call",
					"call_id":   b.ToolID,
					"name":      b.ToolName,
					"arguments": string(ensureJSONObject(b.ToolInput)),
				}
				if b.ToolNamespace != "" {
					item["namespace"] = b.ToolNamespace
				}
				input = append(input, item)
			case BlockToolResult:
				input = append(input, map[string]any{
					"type":    "function_call_output",
					"call_id": b.ToolID,
					"output":  rawResultToText(b.ToolResult),
				})
			}
		}
	}
	body["input"] = input
	if len(ir.Tools) > 0 {
		tools := make([]map[string]any, 0, len(ir.Tools))
		for _, t := range ir.Tools {
			entry := map[string]any{
				"type":       "function",
				"name":       t.Name,
				"parameters": ensureJSONObject(t.Schema),
			}
			if t.Description != "" {
				entry["description"] = t.Description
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

// ParseResponsesResponse decodes an OpenAI Responses API payload into canonical IR.
func ParseResponsesResponse(raw json.RawMessage) (IRResponse, error) {
	var in struct {
		ID                string `json:"id"`
		Model             string `json:"model"`
		Status            string `json:"status"`
		IncompleteDetails *struct {
			Reason string `json:"reason"`
		} `json:"incomplete_details"`
		Output []json.RawMessage `json:"output"`
		Usage  struct {
			InputTokens        int64 `json:"input_tokens"`
			OutputTokens       int64 `json:"output_tokens"`
			InputTokensDetails *struct {
				CachedTokens int64 `json:"cached_tokens"`
			} `json:"input_tokens_details"`
			OutputTokensDetails *struct {
				ReasoningTokens int64 `json:"reasoning_tokens"`
			} `json:"output_tokens_details"`
		} `json:"usage"`
	}
	if err := json.Unmarshal(raw, &in); err != nil {
		return IRResponse{}, fmt.Errorf("parse responses response: %w", err)
	}
	resp := IRResponse{
		ID:            in.ID,
		Model:         in.Model,
		Role:          "assistant",
		StopReason:    StopEndTurn,
		RawStopReason: in.Status,
		Usage: IRUsage{
			InputTokens:  in.Usage.InputTokens,
			OutputTokens: in.Usage.OutputTokens,
		},
	}
	if in.Usage.InputTokensDetails != nil {
		resp.Usage.CacheRead = in.Usage.InputTokensDetails.CachedTokens
	}
	if in.Usage.OutputTokensDetails != nil {
		resp.Usage.ReasoningTokens = in.Usage.OutputTokensDetails.ReasoningTokens
	}
	hasTool := false
	for _, oraw := range in.Output {
		var item struct {
			Type      string `json:"type"`
			CallID    string `json:"call_id"`
			Name      string `json:"name"`
			Namespace string `json:"namespace"`
			Arguments string `json:"arguments"`
			Content   []struct {
				Type string `json:"type"`
				Text string `json:"text"`
			} `json:"content"`
			Summary []struct {
				Text string `json:"text"`
			} `json:"summary"`
		}
		if err := json.Unmarshal(oraw, &item); err != nil {
			continue
		}
		switch item.Type {
		case "message":
			for _, c := range item.Content {
				if c.Text != "" {
					resp.Content = append(resp.Content, IRBlock{Type: BlockText, Text: c.Text})
				}
			}
		case "function_call":
			hasTool = true
			resp.Content = append(resp.Content, IRBlock{
				Type:          BlockToolUse,
				ToolID:        item.CallID,
				ToolName:      item.Name,
				ToolNamespace: item.Namespace,
				ToolInput:     ensureJSONObject(json.RawMessage(item.Arguments)),
			})
		case "reasoning":
			var parts []string
			for _, s := range item.Summary {
				if s.Text != "" {
					parts = append(parts, s.Text)
				}
			}
			if len(parts) > 0 {
				resp.Content = append(resp.Content, IRBlock{Type: BlockThinking, Text: strings.Join(parts, "\n")})
			}
		}
	}
	if in.Status == "incomplete" && in.IncompleteDetails != nil {
		switch in.IncompleteDetails.Reason {
		case "max_output_tokens":
			resp.StopReason = StopMaxTokens
		case "content_filter":
			resp.StopReason = StopContentFilter
		}
	} else if hasTool {
		resp.StopReason = StopToolUse
	}
	return resp, nil
}

// RenderResponsesResponse renders a canonical IRResponse as an OpenAI Responses API payload.
func RenderResponsesResponse(ir IRResponse) ([]byte, error) {
	output := make([]map[string]any, 0, len(ir.Content))
	for _, b := range ir.Content {
		switch b.Type {
		case BlockText:
			output = append(output, map[string]any{
				"type": "message",
				"role": "assistant",
				"content": []map[string]any{{
					"type": "output_text",
					"text": b.Text,
				}},
			})
		case BlockToolUse:
			item := map[string]any{
				"type":      "function_call",
				"call_id":   b.ToolID,
				"name":      b.ToolName,
				"arguments": string(ensureJSONObject(b.ToolInput)),
			}
			if b.ToolNamespace != "" {
				item["namespace"] = b.ToolNamespace
			}
			output = append(output, item)
		case BlockThinking:
			output = append(output, map[string]any{
				"type":    "reasoning",
				"summary": []map[string]any{{"type": "summary_text", "text": b.Text}},
			})
		}
	}
	status := "completed"
	if ir.StopReason == StopMaxTokens || ir.StopReason == StopContentFilter {
		status = "incomplete"
	}
	out := map[string]any{
		"id":     ir.ID,
		"object": "response",
		"model":  ir.Model,
		"status": status,
		"output": output,
		"usage": map[string]int64{
			"input_tokens":  ir.Usage.InputTokens,
			"output_tokens": ir.Usage.OutputTokens,
		},
	}
	return json.Marshal(out)
}
