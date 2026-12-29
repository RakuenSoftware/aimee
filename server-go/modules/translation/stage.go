package translation

import (
	"bytes"
	"encoding/json"
	"fmt"
	"io"

	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

const (
	PrincipalRef uint32 = 4

	StageTranslateRequest     uint32 = 1
	EventTranslateRequest     uint32 = 4096 + PrincipalRef*256 + StageTranslateRequest // 5121
	StageTranslateResponse    uint32 = 2
	EventTranslateResponse    uint32 = 4096 + PrincipalRef*256 + StageTranslateResponse // 5122
	StageTranslateStreamDelta uint32 = 3
	EventTranslateStreamDelta uint32 = 4096 + PrincipalRef*256 + StageTranslateStreamDelta // 5123
)

type TranslateRequestPayload struct {
	Version    int             `json:"version"`
	SourceWire WireProtocol    `json:"source_wire"`
	TargetWire WireProtocol    `json:"target_wire"`
	Payload    json.RawMessage `json:"payload"`
}

type TranslateRequestReply struct {
	TargetWire WireProtocol    `json:"target_wire"`
	IR         *IRRequest      `json:"ir,omitempty"`
	Payload    json.RawMessage `json:"payload,omitempty"`
}

type TranslateResponsePayload struct {
	Version    int             `json:"version"`
	SourceWire WireProtocol    `json:"source_wire"`
	TargetWire WireProtocol    `json:"target_wire"`
	Payload    json.RawMessage `json:"payload"`
}

type TranslateResponseReply struct {
	TargetWire WireProtocol    `json:"target_wire"`
	IR         *IRResponse     `json:"ir,omitempty"`
	Payload    json.RawMessage `json:"payload,omitempty"`
}

type TranslateStreamPayload struct {
	Version       int                  `json:"version"`
	SourceWire    WireProtocol         `json:"source_wire"`
	EventType     string               `json:"event_type,omitempty"`
	Payload       json.RawMessage      `json:"payload"`
	OpenAIState   *OpenAIStreamState   `json:"openai_state,omitempty"`
	ConverseState *ConverseStreamState `json:"converse_state,omitempty"`
}

type TranslateStreamReply struct {
	Deltas        []IRDelta            `json:"deltas"`
	OpenAIState   *OpenAIStreamState   `json:"openai_state,omitempty"`
	ConverseState *ConverseStreamState `json:"converse_state,omitempty"`
}

// TranslateRequest converts an LLM request payload between wire formats via canonical IR.
func TranslateRequest(source, target WireProtocol, raw json.RawMessage) (TranslateRequestReply, error) {
	var ir IRRequest
	var err error
	switch source {
	case WireAnthropic:
		ir, err = ParseAnthropicRequest(raw)
	case WireOpenAIChat:
		ir, err = ParseOpenAIChatRequest(raw)
	case WireResponses:
		ir, err = ParseResponsesRequest(raw)
	case WireIR:
		err = json.Unmarshal(raw, &ir)
	default:
		return TranslateRequestReply{}, fmt.Errorf("unsupported source wire %q", source)
	}
	if err != nil {
		return TranslateRequestReply{}, err
	}
	if target == WireIR {
		return TranslateRequestReply{TargetWire: WireIR, IR: &ir}, nil
	}
	var out []byte
	switch target {
	case WireAnthropic:
		out, err = BuildAnthropicRequest(ir)
	case WireOpenAIChat:
		out, err = BuildOpenAIChatRequest(ir)
	case WireResponses:
		out, err = BuildResponsesRequest(ir)
	case WireBedrockConverse:
		out, err = BuildBedrockConverseRequest(ir)
	default:
		return TranslateRequestReply{}, fmt.Errorf("unsupported target wire %q", target)
	}
	if err != nil {
		return TranslateRequestReply{}, err
	}
	return TranslateRequestReply{TargetWire: target, Payload: out}, nil
}

// TranslateResponse converts an LLM response payload between wire formats via canonical IR.
func TranslateResponse(source, target WireProtocol, raw json.RawMessage) (TranslateResponseReply, error) {
	var ir IRResponse
	var err error
	switch source {
	case WireAnthropic:
		ir, err = ParseAnthropicResponse(raw)
	case WireOpenAIChat:
		ir, err = ParseOpenAIChatResponse(raw)
	case WireResponses:
		ir, err = ParseResponsesResponse(raw)
	case WireBedrockConverse:
		ir, err = ParseBedrockConverseResponse(raw)
	case WireIR:
		err = json.Unmarshal(raw, &ir)
	default:
		return TranslateResponseReply{}, fmt.Errorf("unsupported source wire %q", source)
	}
	if err != nil {
		return TranslateResponseReply{}, err
	}
	if target == WireIR {
		return TranslateResponseReply{TargetWire: WireIR, IR: &ir}, nil
	}
	var out []byte
	switch target {
	case WireAnthropic:
		out, err = RenderAnthropicResponse(ir)
	case WireOpenAIChat:
		out, err = RenderOpenAIChatResponse(ir)
	case WireResponses:
		out, err = RenderResponsesResponse(ir)
	default:
		return TranslateResponseReply{}, fmt.Errorf("unsupported target wire %q", target)
	}
	if err != nil {
		return TranslateResponseReply{}, err
	}
	return TranslateResponseReply{TargetWire: target, Payload: out}, nil
}

// Handle serves the translation module's bus stages (5121..5123).
func Handle(invocation ring.ModuleInvocation, frame []byte) ([]byte, ring.ModuleStatus) {
	if invocation.Cancelled() {
		return nil, ring.ModuleStatusCancelled
	}
	switch invocation.StageID {
	case StageTranslateRequest:
		var req TranslateRequestPayload
		dec := json.NewDecoder(bytes.NewReader(frame))
		dec.DisallowUnknownFields()
		if err := dec.Decode(&req); err != nil || dec.Decode(new(any)) != io.EOF || req.Version != 1 || len(req.Payload) == 0 {
			return nil, ring.ModuleStatusInvalidRequest
		}
		reply, err := TranslateRequest(req.SourceWire, req.TargetWire, req.Payload)
		if err != nil {
			return nil, ring.ModuleStatusInvalidRequest
		}
		out, err := json.Marshal(reply)
		if err != nil {
			return nil, ring.ModuleStatusInternal
		}
		return out, ring.ModuleStatusOK

	case StageTranslateResponse:
		var req TranslateResponsePayload
		dec := json.NewDecoder(bytes.NewReader(frame))
		dec.DisallowUnknownFields()
		if err := dec.Decode(&req); err != nil || dec.Decode(new(any)) != io.EOF || req.Version != 1 || len(req.Payload) == 0 {
			return nil, ring.ModuleStatusInvalidRequest
		}
		reply, err := TranslateResponse(req.SourceWire, req.TargetWire, req.Payload)
		if err != nil {
			return nil, ring.ModuleStatusInvalidRequest
		}
		out, err := json.Marshal(reply)
		if err != nil {
			return nil, ring.ModuleStatusInternal
		}
		return out, ring.ModuleStatusOK

	case StageTranslateStreamDelta:
		var req TranslateStreamPayload
		dec := json.NewDecoder(bytes.NewReader(frame))
		dec.DisallowUnknownFields()
		if err := dec.Decode(&req); err != nil || dec.Decode(new(any)) != io.EOF || req.Version != 1 || len(req.Payload) == 0 {
			return nil, ring.ModuleStatusInvalidRequest
		}
		var reply TranslateStreamReply
		var err error
		switch req.SourceWire {
		case WireOpenAIChat:
			st := req.OpenAIState
			if st == nil {
				st = &OpenAIStreamState{}
			}
			reply.Deltas, err = OpenAIChunkToDeltas(req.Payload, st)
			reply.OpenAIState = st
		case WireAnthropic:
			reply.Deltas, err = AnthropicStreamEventToDeltas(req.EventType, req.Payload)
		case WireBedrockConverse:
			st := req.ConverseState
			if st == nil {
				st = &ConverseStreamState{}
			}
			reply.Deltas, err = BedrockStreamEventToDeltas(req.EventType, req.Payload, st)
			reply.ConverseState = st
		default:
			return nil, ring.ModuleStatusInvalidRequest
		}
		if err != nil {
			return nil, ring.ModuleStatusInvalidRequest
		}
		out, err := json.Marshal(reply)
		if err != nil {
			return nil, ring.ModuleStatusInternal
		}
		return out, ring.ModuleStatusOK

	default:
		return nil, ring.ModuleStatusInvalidRequest
	}
}
