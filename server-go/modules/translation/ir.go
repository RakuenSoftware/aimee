package translation

import (
	"encoding/json"
	"strings"
)

// WireProtocol identifies the external LLM wire protocol being translated to or from IR.
type WireProtocol string

const (
	WireAnthropic       WireProtocol = "anthropic"
	WireOpenAIChat      WireProtocol = "openai_chat"
	WireResponses       WireProtocol = "responses"
	WireBedrockConverse WireProtocol = "bedrock_converse"
	WireIR              WireProtocol = "ir"
)

// BlockType identifies a canonical IR content block kind (mirrors aimee_block_type_t).
type BlockType string

const (
	BlockText       BlockType = "text"
	BlockToolUse    BlockType = "tool_use"
	BlockToolResult BlockType = "tool_result"
	BlockImage      BlockType = "image"
	BlockDocument   BlockType = "document"
	BlockThinking   BlockType = "thinking"
	BlockUnknown    BlockType = "unknown"
)

// StopReason is the canonical turn termination reason (mirrors aimee_stop_reason_t).
type StopReason string

const (
	StopUnknown       StopReason = "unknown"
	StopEndTurn       StopReason = "end_turn"
	StopMaxTokens     StopReason = "max_tokens"
	StopToolUse       StopReason = "tool_use"
	StopStopSequence  StopReason = "stop_sequence"
	StopContentFilter StopReason = "content_filter"
	StopError         StopReason = "error"
)

// IRBlock is a canonical content block inside a system prompt, message, or response.
type IRBlock struct {
	Type              BlockType       `json:"type"`
	Text              string          `json:"text,omitempty"`
	ThinkingSignature string          `json:"thinking_signature,omitempty"`
	ToolID            string          `json:"tool_id,omitempty"`
	ToolName          string          `json:"tool_name,omitempty"`
	ToolNamespace     string          `json:"tool_namespace,omitempty"`
	ToolInput         json.RawMessage `json:"tool_input,omitempty"`
	ToolResult        json.RawMessage `json:"tool_result,omitempty"`
	ToolIsError       bool            `json:"tool_is_error,omitempty"`
	MediaType         string          `json:"media_type,omitempty"`
	MediaRef          string          `json:"media_ref,omitempty"`
	CacheControl      string          `json:"cache_control,omitempty"`
}

// IRMessage is a single conversation turn in canonical IR.
type IRMessage struct {
	Role   string    `json:"role"`
	Blocks []IRBlock `json:"blocks"`
}

// IRTool describes a declared function/tool in canonical IR.
type IRTool struct {
	Name         string          `json:"name"`
	Description  string          `json:"description,omitempty"`
	Schema       json.RawMessage `json:"schema,omitempty"`
	CacheControl string          `json:"cache_control,omitempty"`
}

// IRRequest is the protocol-neutral LLM request (mirrors aimee_request_t).
type IRRequest struct {
	Model         string          `json:"model,omitempty"`
	System        []IRBlock       `json:"system,omitempty"`
	Messages      []IRMessage     `json:"messages,omitempty"`
	Tools         []IRTool        `json:"tools,omitempty"`
	ToolChoice    json.RawMessage `json:"tool_choice,omitempty"`
	MaxTokens     *int            `json:"max_tokens,omitempty"`
	Temperature   *float64        `json:"temperature,omitempty"`
	TopP          *float64        `json:"top_p,omitempty"`
	TopK          *int            `json:"top_k,omitempty"`
	Stream        bool            `json:"stream,omitempty"`
	StopSequences []string        `json:"stop_sequences,omitempty"`
	Metadata      json.RawMessage `json:"metadata,omitempty"`
	ServiceTier   string          `json:"service_tier,omitempty"`
	Thinking      json.RawMessage `json:"thinking,omitempty"`
	Frontend      WireProtocol    `json:"frontend,omitempty"`
}

// IRUsage captures canonical token accounting across providers.
type IRUsage struct {
	InputTokens     int64 `json:"input_tokens,omitempty"`
	OutputTokens    int64 `json:"output_tokens,omitempty"`
	CacheRead       int64 `json:"cache_read,omitempty"`
	CacheWrite      int64 `json:"cache_write,omitempty"`
	ReasoningTokens int64 `json:"reasoning_tokens,omitempty"`
}

// IRResponse is the protocol-neutral LLM response (mirrors aimee_response_t).
type IRResponse struct {
	ID            string     `json:"id,omitempty"`
	Model         string     `json:"model,omitempty"`
	Role          string     `json:"role,omitempty"`
	Content       []IRBlock  `json:"content,omitempty"`
	StopReason    StopReason `json:"stop_reason"`
	RawStopReason string     `json:"raw_stop_reason,omitempty"`
	Usage         IRUsage    `json:"usage,omitempty"`
}

// DeltaType identifies a streaming delta event (mirrors aimee_delta_type_t).
type DeltaType string

const (
	DeltaTurnStart  DeltaType = "turn_start"
	DeltaBlockStart DeltaType = "block_start"
	DeltaBlockDelta DeltaType = "block_delta"
	DeltaBlockStop  DeltaType = "block_stop"
	DeltaTurnStop   DeltaType = "turn_stop"
	DeltaError      DeltaType = "error"
)

// IRDelta is a single streaming event in canonical IR (mirrors aimee_delta_t).
type IRDelta struct {
	Type          DeltaType  `json:"type"`
	BlockID       int        `json:"block_id,omitempty"`
	Kind          BlockType  `json:"kind,omitempty"`
	ToolID        string     `json:"tool_id,omitempty"`
	ToolName      string     `json:"tool_name,omitempty"`
	TextDelta     string     `json:"text_delta,omitempty"`
	ToolArgsDelta string     `json:"tool_args_delta,omitempty"`
	StopReason    StopReason `json:"stop_reason,omitempty"`
	Usage         *IRUsage   `json:"usage,omitempty"`
	ErrorMessage  string     `json:"error_message,omitempty"`
}

// jsonFirstTokenByte returns the first non-whitespace byte of raw, or 0 if empty.
func jsonFirstTokenByte(raw json.RawMessage) byte {
	for i := 0; i < len(raw); i++ {
		switch raw[i] {
		case ' ', '\t', '\r', '\n':
			continue
		default:
			return raw[i]
		}
	}
	return 0
}

func rawResultToText(raw json.RawMessage) string {
	switch jsonFirstTokenByte(raw) {
	case 0:
		return ""
	case '"':
		var s string
		if err := json.Unmarshal(raw, &s); err == nil {
			return s
		}
	case '[':
		var blocks []struct {
			Type string `json:"type"`
			Text string `json:"text"`
		}
		if err := json.Unmarshal(raw, &blocks); err == nil && len(blocks) > 0 {
			total := 0
			for _, b := range blocks {
				total += len(b.Text) + 1
			}
			var sb strings.Builder
			sb.Grow(total)
			for i, b := range blocks {
				if i > 0 && b.Text != "" {
					sb.WriteByte('\n')
				}
				sb.WriteString(b.Text)
			}
			if sb.Len() > 0 {
				return sb.String()
			}
		}
	}
	return string(raw)
}

func ensureJSONObject(raw json.RawMessage) json.RawMessage {
	switch jsonFirstTokenByte(raw) {
	case '{':
		if json.Valid(raw) {
			return raw
		}
	case '"':
		var str string
		if err := json.Unmarshal(raw, &str); err == nil {
			b := json.RawMessage(str)
			if jsonFirstTokenByte(b) == '{' && json.Valid(b) {
				return b
			}
		}
	}
	return json.RawMessage(`{}`)
}
