package families

import "testing"

func TestSessionIRCanonicalValidation(t *testing.T) {
	t.Parallel()
	for _, event := range []string{
		`{"kind":"delta","message_id":"a","role":"assistant","payload":{"type":"BLOCK_START","kind":"text","block_id":0,"message_group":2}}`,
		`{"kind":"delta","message_id":"a","role":"assistant","payload":{"type":"BLOCK_START","kind":"thinking","block_id":0,"thinking_id":"rs_1"}}`,
		`{"kind":"delta","message_id":"a","role":"assistant","payload":{"type":"BLOCK_DELTA","kind":"thinking","block_id":0,"thinking_id":"rs_1","encrypted_content":"cipher"}}`,
		`{"kind":"child_execution","payload":{"session_id":"child","turn_id":"run","role":"review","status":"running"}}`,
		`{"kind":"projection","payload":{"model":"model-b","boundary":"request","omitted_reasoning_blocks":2,"omitted_opaque_state_blocks":1}}`,
		`{"kind":"delta","message_id":"a","role":"assistant","payload":{"type":"BLOCK_START","kind":"thinking","block_id":0,"text_delta":"initial","signature_delta":"sig","redacted_content":"opaque"}}`,
		`{"kind":"delta","message_id":"a","role":"assistant","payload":{"type":"BLOCK_DELTA","kind":"thinking","block_id":0,"signature_delta":"nature"}}`,
		`{"kind":"delta","message_id":"a","role":"assistant","payload":{"type":"BLOCK_START","kind":"tool_use","block_id":1,"tool_id":"call","name":"read","namespace":"files","input":{"path":"a"}}}`,
		`{"kind":"message","message_id":"grouped","payload":{"role":"assistant","blocks":[{"type":"text","text":"exact part","message_group":1}]}}`,
		`{"kind":"message","message_id":"u","payload":{"role":"user","blocks":[{"type":"text","text":"hello"},{"type":"image","media_type":"image/png","media_ref":"artifact:a"}]}}`,
		`{"kind":"message","message_id":"a","payload":{"role":"assistant","blocks":[{"type":"thinking","text":"reason","signature":"opaque","thinking_id":"rs_1","encrypted_content":"cipher","redacted_content":"redacted","cache_control":"ephemeral"},{"type":"tool_use","tool_id":"a","name":"bash","input":{"command":"pwd"}}]}}`,
		`{"kind":"message","message_id":"t","payload":{"role":"tool","blocks":[{"type":"tool_result","tool_id":"a","content":{"stdout":"/workspace"},"is_error":false}]}}`,
		`{"kind":"delta","message_id":"a","role":"assistant","payload":{"type":"BLOCK_DELTA","kind":"tool_use","block_id":0,"tool_args_delta":"{"}}`,
		`{"kind":"delta","message_id":"a","role":"assistant","payload":{"type":"TURN_STOP","usage_in":12,"usage_out":5,"usage_cache_read":3,"usage_cache_write":2,"usage_reasoning":1,"stop_reason":"tool_use","raw_stop_reason":"pause_turn"}}`,
		`{"kind":"control_request","request_id":"p","control_kind":"permission","payload":{"options":["allow","deny"]}}`,
		`{"kind":"control_response","request_id":"p","control_kind":"permission","payload":{"decision":"deny"}}`,
		`{"kind":"execution","payload":{"status":"running"}}`,
		`{"kind":"execution","payload":{"status":"failed","error":"runtime unavailable"}}`,
	} {
		if !validSessionIREvent([]byte(event)) {
			t.Errorf("rejected canonical event %s", event)
		}
	}
	for _, event := range []string{
		`{"kind":"delta","message_id":"a","role":"assistant","payload":{"type":"BLOCK_START","kind":"text","block_id":0,"message_group":null}}`,
		`{"kind":"delta","message_id":"a","role":"assistant","payload":{"type":"BLOCK_START","kind":"text","block_id":0,"message_group":0}}`,
		`{"kind":"delta","message_id":"a","role":"assistant","payload":{"type":"BLOCK_START","kind":"text","block_id":0,"message_group":1.5}}`,
		`{"kind":"delta","message_id":"a","role":"assistant","payload":{"type":"BLOCK_START","kind":"thinking","block_id":0,"message_group":1}}`,
		`{"kind":"delta","message_id":"a","role":"assistant","payload":{"type":"TURN_STOP","message_group":2}}`,

		`{"kind":"delta","message_id":"a","role":"assistant","payload":{"type":"BLOCK_START","kind":"text","block_id":0,"thinking_id":"rs_1"}}`,
		`{"kind":"delta","message_id":"a","role":"assistant","payload":{"type":"BLOCK_DELTA","kind":"thinking","block_id":0,"encrypted_content":null}}`,
		`{"kind":"delta","message_id":"a","role":"assistant","payload":{"type":"BLOCK_START","kind":"thinking","block_id":0,"thinking_id":42}}`,
		`{"kind":"delta","message_id":"a","role":"assistant","payload":{"type":"TURN_STOP","thinking_id":"rs_1"}}`,
		`{"kind":"delta","message_id":"a","role":"assistant","payload":{"type":"BLOCK_STOP","kind":"thinking","block_id":0,"encrypted_content":"cipher"}}`,
		`{"kind":"child_execution","payload":{"session_id":"child","turn_id":"run","role":"review","status":"invented"}}`,
		`{"kind":"child_execution","payload":{"session_id":"","turn_id":"run","role":"review","status":"running"}}`,
		`{"kind":"child_execution","payload":{"session_id":"child","turn_id":"run","status":"running"}}`,
		`{"kind":"child_execution","payload":{"session_id":"child","turn_id":"run","role":"review","status":"running","prompt":"must remain private"}}`,
		`{"kind":"projection","payload":{"model":"model-b","boundary":"request","omitted_reasoning_blocks":2,"omitted_opaque_state_blocks":3}}`,
		`{"kind":"projection","payload":{"model":"model-b","boundary":"request","omitted_reasoning_blocks":2}}`,
		`{"kind":"projection","payload":{"model":"model-b","boundary":"request","omitted_reasoning_blocks":2,"omitted_opaque_state_blocks":-1}}`,
		`{"kind":"delta","message_id":"m","role":"assistant","payload":{"type":"TURN_STOP","raw_stop_reason":123}}`,
		`{"kind":"delta","message_id":"m","role":"assistant","payload":{"type":"TURN_START","raw_stop_reason":"stop"}}`,
		`{"kind":"delta","message_id":"m","role":"assistant","payload":{"type":"BLOCK_DELTA","kind":"text","block_id":0,"signature_delta":"bad"}}`,
		`{"kind":"delta","message_id":"m","role":"assistant","payload":{"type":"BLOCK_START","kind":"text","block_id":0,"input":{}}}`,
		`{"kind":"delta","message_id":"m","role":"assistant","payload":{"type":"BLOCK_START","kind":"tool_use","block_id":0,"tool_id":"call","name":"read","input":[]}}`,
		`{"kind":"message","message_id":"bad","payload":{"role":"assistant","blocks":[{"type":"text","text":"x","message_group":0}]}}`,
		`{"kind":"message","message_id":"bad","payload":{"role":"assistant","blocks":[{"type":"text","text":"x","message_group":1.5}]}}`,
		`null`, `[]`, `{}`, `{"kind":"message","payload":null}`,
		`{"kind":"message","message_id":"m","payload":{"role":"assistant","blocks":null}}`,
		`{"kind":"message","message_id":"m","payload":{"role":"assistant","blocks":[{"type":"native","text":"lost tool"}]}}`,
		`{"kind":"message","message_id":"m","payload":{"role":"assistant","blocks":[{"type":"tool_use","name":"bash"}]}}`,
		`{"kind":"message","message_id":"m","payload":{"role":"assistant","blocks":[{"type":"text","text":42}]}}`,
		`{"kind":"message","message_id":"m","payload":{"role":"assistant","blocks":[{"type":"text","text":"x","raw":{"native":"sidecar"}}]}}`,
		`{"kind":"delta","message_id":"m","role":"assistant","payload":{"type":"BLOCK_START","block_id":0,"kind":"tool_use"}}`,
		`{"kind":"delta","message_id":"m","role":"assistant","payload":{"type":"BLOCK_DELTA","block_id":0.5,"kind":"text","text_delta":"x"}}`,
		`{"kind":"delta","message_id":"m","role":"assistant","payload":{"type":"BLOCK_DELTA","block_id":0,"kind":"text","tool_args_delta":"{"}}`,
		`{"kind":"delta","message_id":"m","role":"assistant","payload":{"type":"TURN_STOP","usage_in":-1}}`,
		`{"kind":"delta","message_id":"m","role":"assistant","payload":{"type":"TURN_STOP","usage_cache_read":-1}}`,
		`{"kind":"control_response","control_kind":"permission","payload":{}}`,
		`{"kind":"control_request","request_id":"p","control_kind":"permission","payload":[]}`,
		`{"kind":"execution","payload":{"status":"invented"}}`,
		`{"kind":"execution","payload":{"status":"running"}} {}`,
	} {
		if validSessionIREvent([]byte(event)) {
			t.Errorf("accepted malformed event %s", event)
		}
	}
}
