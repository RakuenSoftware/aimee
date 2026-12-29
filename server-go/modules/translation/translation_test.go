package translation

import (
	"encoding/json"
	"testing"

	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

func TestAnthropicToOpenAIAndBedrockRequestTranslation(t *testing.T) {
	raw := json.RawMessage(`{
		"model": "claude-sonnet-4-6",
		"max_tokens": 1024,
		"system": [{"type":"text","text":"Be concise."}],
		"messages": [
			{"role":"user","content":"Check weather in NYC"},
			{"role":"assistant","content":[
				{"type":"thinking","thinking":"need tool","signature":"sig-123"},
				{"type":"tool_use","id":"call_1","name":"get_weather","input":{"city":"NYC"}}
			]},
			{"role":"user","content":[
				{"type":"tool_result","tool_use_id":"call_1","content":"72F sunny"}
			]}
		],
		"tools": [{
			"name":"get_weather",
			"description":"Lookup weather",
			"input_schema":{"type":"object","properties":{"city":{"type":"string"}}}
		}]
	}`)

	// Anthropic -> OpenAI Chat
	oaiReply, err := TranslateRequest(WireAnthropic, WireOpenAIChat, raw)
	if err != nil {
		t.Fatalf("anthropic->openai: %v", err)
	}
	var oai map[string]any
	if err := json.Unmarshal(oaiReply.Payload, &oai); err != nil {
		t.Fatalf("unmarshal openai: %v", err)
	}
	msgs, _ := oai["messages"].([]any)
	if len(msgs) != 4 { // system, user, assistant tool_call, tool result
		t.Fatalf("openai messages = %d, want 4 (%s)", len(msgs), string(oaiReply.Payload))
	}

	// Anthropic -> Bedrock Converse
	bedReply, err := TranslateRequest(WireAnthropic, WireBedrockConverse, raw)
	if err != nil {
		t.Fatalf("anthropic->bedrock: %v", err)
	}
	var bed map[string]any
	if err := json.Unmarshal(bedReply.Payload, &bed); err != nil {
		t.Fatalf("unmarshal bedrock: %v", err)
	}
	if _, ok := bed["toolConfig"]; !ok {
		t.Fatalf("bedrock request missing toolConfig: %s", string(bedReply.Payload))
	}

	// Anthropic -> Responses -> IR roundtrip preserves namespace & tools
	respReq, err := TranslateRequest(WireAnthropic, WireResponses, raw)
	if err != nil {
		t.Fatalf("anthropic->responses: %v", err)
	}
	irBack, err := TranslateRequest(WireResponses, WireIR, respReq.Payload)
	if err != nil || irBack.IR == nil || len(irBack.IR.Tools) != 1 || irBack.IR.Tools[0].Name != "get_weather" {
		t.Fatalf("responses->ir roundtrip failed: err=%v ir=%+v", err, irBack.IR)
	}
}

func TestOpenAIReasoningAndBedrockResponseTranslation(t *testing.T) {
	oaiResp := json.RawMessage(`{
		"id":"chatcmpl-1",
		"model":"qwen3-32b",
		"choices":[{
			"finish_reason":"stop",
			"message":{"role":"assistant","content":"<think>step 1</think>Final answer"}
		}],
		"usage":{"prompt_tokens":100,"completion_tokens":20}
	}`)
	anth, err := TranslateResponse(WireOpenAIChat, WireAnthropic, oaiResp)
	if err != nil {
		t.Fatalf("openai->anthropic response: %v", err)
	}
	ir, err := ParseAnthropicResponse(anth.Payload)
	if err != nil {
		t.Fatalf("parse anthropic response: %v", err)
	}
	if len(ir.Content) != 2 || ir.Content[0].Type != BlockThinking || ir.Content[0].Text != "step 1" ||
		ir.Content[1].Type != BlockText || ir.Content[1].Text != "Final answer" {
		t.Fatalf("unexpected content blocks: %+v", ir.Content)
	}

	bedResp := json.RawMessage(`{
		"stopReason":"tool_use",
		"output":{"message":{"role":"assistant","content":[
			{"toolUse":{"toolUseId":"tu-9","name":"read_file","input":{"path":"a.go"}}}
		]}},
		"usage":{"inputTokens":50,"outputTokens":10,"cacheReadInputTokens":25}
	}`)
	oaiOut, err := TranslateResponse(WireBedrockConverse, WireOpenAIChat, bedResp)
	if err != nil {
		t.Fatalf("bedrock->openai response: %v", err)
	}
	back, err := ParseOpenAIChatResponse(oaiOut.Payload)
	if err != nil || back.StopReason != StopToolUse || len(back.Content) != 1 || back.Content[0].ToolName != "read_file" {
		t.Fatalf("bedrock->openai parse failed: err=%v back=%+v", err, back)
	}
}

func TestStreamDeltaStageAndOpenAIToolStreaming(t *testing.T) {
	chunk1, _ := json.Marshal(TranslateStreamPayload{
		Version:    1,
		SourceWire: WireOpenAIChat,
		Payload:    json.RawMessage(`{"choices":[{"delta":{"content":"Hello "}}]}`),
	})
	resp1, status := Handle(ring.ModuleInvocation{StageID: StageTranslateStreamDelta}, chunk1)
	if status != ring.ModuleStatusOK {
		t.Fatalf("chunk1 status = %v", status)
	}
	var r1 TranslateStreamReply
	if err := json.Unmarshal(resp1, &r1); err != nil {
		t.Fatalf("unmarshal r1: %v", err)
	}
	if len(r1.Deltas) != 3 || r1.Deltas[0].Type != DeltaTurnStart || r1.Deltas[2].TextDelta != "Hello " {
		t.Fatalf("unexpected chunk1 deltas: %+v", r1.Deltas)
	}

	chunk2, _ := json.Marshal(TranslateStreamPayload{
		Version:     1,
		SourceWire:  WireOpenAIChat,
		OpenAIState: r1.OpenAIState,
		Payload:     json.RawMessage(`{"choices":[{"delta":{"tool_calls":[{"index":0,"id":"c1","function":{"name":"ls","arguments":"{\"p\":\".\"}"}}]},"finish_reason":"tool_calls"}]}`),
	})
	resp2, status := Handle(ring.ModuleInvocation{StageID: StageTranslateStreamDelta}, chunk2)
	if status != ring.ModuleStatusOK {
		t.Fatalf("chunk2 status = %v", status)
	}
	var r2 TranslateStreamReply
	if err := json.Unmarshal(resp2, &r2); err != nil {
		t.Fatalf("unmarshal r2: %v", err)
	}
	if len(r2.Deltas) < 4 || r2.Deltas[len(r2.Deltas)-1].StopReason != StopToolUse {
		t.Fatalf("unexpected chunk2 deltas: %+v", r2.Deltas)
	}
}

func TestHandleStageValidation(t *testing.T) {
	req, _ := json.Marshal(TranslateRequestPayload{
		Version:    1,
		SourceWire: WireAnthropic,
		TargetWire: WireOpenAIChat,
		Payload:    json.RawMessage(`{"model":"m","messages":[{"role":"user","content":"hi"}]}`),
	})
	out, status := Handle(ring.ModuleInvocation{StageID: StageTranslateRequest}, req)
	if status != ring.ModuleStatusOK || len(out) == 0 {
		t.Fatalf("stage 1 failed: status=%v out=%s", status, string(out))
	}
	if _, st := Handle(ring.ModuleInvocation{StageID: StageTranslateRequest}, []byte(`{"version":2}`)); st != ring.ModuleStatusInvalidRequest {
		t.Fatalf("expected invalid request, got %v", st)
	}
	if _, st := Handle(ring.ModuleInvocation{StageID: 99}, req); st != ring.ModuleStatusInvalidRequest {
		t.Fatalf("expected invalid stage, got %v", st)
	}
}
