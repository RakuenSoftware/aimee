// Package ir defines the pure canonical wire contract shared by producers,
// storage and module consumers. It owns no state, I/O, policy or module calls.
package ir

import (
	"bytes"
	"encoding/json"
	"io"
	"strings"
	"unicode/utf8"
)

// Block retains typed structure and treats tool input/result JSON as opaque values.
type Block struct {
	InputAttachment  *InputAttachment `json:"input_attachment,omitempty"`
	ToolSource       *ToolSource      `json:"tool_source,omitempty"`
	Type             string           `json:"type"`
	Text             *string          `json:"text,omitempty"`
	Signature        *string          `json:"signature,omitempty"`
	ThinkingBinding  *string          `json:"thinking_binding,omitempty"`
	RedactedContent  *string          `json:"redacted_content,omitempty"`
	ThinkingID       *string          `json:"thinking_id,omitempty"`
	EncryptedContent *string          `json:"encrypted_content,omitempty"`
	CacheControl     *string          `json:"cache_control,omitempty"`
	CacheTTL         *string          `json:"cache_ttl,omitempty"`
	MessageGroup     *int             `json:"message_group,omitempty"`
	ToolID           string           `json:"tool_id,omitempty"`
	Name             string           `json:"name,omitempty"`
	Namespace        string           `json:"namespace,omitempty"`
	Input            json.RawMessage  `json:"input,omitempty"`
	Content          json.RawMessage  `json:"content,omitempty"`
	IsError          *bool            `json:"is_error,omitempty"`
	MediaType        string           `json:"media_type,omitempty"`
	MediaRef         string           `json:"media_ref,omitempty"`
	Context          *Context         `json:"context,omitempty"`
}
type Context struct {
	Origin         int    `json:"origin,omitempty"`
	Authority      int    `json:"authority,omitempty"`
	Trust          int    `json:"trust,omitempty"`
	Sensitivity    int    `json:"sensitivity,omitempty"`
	ModelVisible   bool   `json:"model_visible,omitempty"`
	RevisionDomain string `json:"revision_domain,omitempty"`
	RevisionScope  string `json:"revision_scope,omitempty"`
	RevisionEpoch  string `json:"revision_epoch,omitempty"`
}

// RefusalDetails is inert provider diagnostics, never model content or approval.
type RefusalDetails struct {
	Category    *string `json:"category"`
	Explanation *string `json:"explanation"`
}

func validRefusalDetails(raw json.RawMessage) bool {
	return ValidJSON(raw) && validRefusalDetailsValidated(raw)
}

func validRefusalDetailsStruct(details *RefusalDetails) bool {
	if details == nil {
		return false
	}
	for _, field := range []struct {
		value *string
		limit int
	}{{details.Category, 64}, {details.Explanation, 4096}} {
		if field.value != nil && (len(*field.value) > field.limit || strings.ContainsRune(*field.value, 0) || !utf8.ValidString(*field.value)) {
			return false
		}
	}
	return true
}

func validRefusalDetailsValidated(raw json.RawMessage) bool {
	var fields map[string]json.RawMessage
	if !decodeValidated(raw, &fields) || len(fields) != 2 || fields["category"] == nil || fields["explanation"] == nil {
		return false
	}
	var details RefusalDetails
	if !decodeValidated(raw, &details) {
		return false
	}
	return validRefusalDetailsStruct(&details)
}

type Message struct {
	ContentScalar bool    `json:"content_scalar,omitempty"`
	Role          string  `json:"role"`
	Blocks        []Block `json:"blocks"`
	Boundary      bool    `json:"_compaction_boundary,omitempty"`
}

// Validate the canonical contract, never a native provider protocol. Stateful
// checks (pending permissions, open blocks, ownership) remain the runtime's job;
// persisting a control response does not authorize its execution.
func ValidSessionEvent(encoded []byte) bool {
	if len(encoded) > 1<<20 || !utf8.Valid(encoded) {
		return false
	}
	var e struct {
		Kind        string          `json:"kind"`
		MessageID   string          `json:"message_id,omitempty"`
		Role        string          `json:"role,omitempty"`
		RequestID   string          `json:"request_id,omitempty"`
		ControlKind string          `json:"control_kind,omitempty"`
		Payload     json.RawMessage `json:"payload"`
		NativeOwner json.RawMessage `json:"native_owner,omitempty"`
		Partial     json.RawMessage `json:"partial,omitempty"`
	}
	if !Decode(encoded, &e) {
		return false
	}
	if e.NativeOwner != nil && (e.Kind != "message" || !ValidNativeExecutionOwner(e.NativeOwner)) {
		return false
	}
	if e.Partial != nil {
		var partial bool
		if e.NativeOwner == nil || !decodeValidated(e.Partial, &partial) || !partial {
			return false
		}
	}
	switch e.Kind {
	case "tool_interruption":
		return ValidToolInterruption(e.Payload)
	case "history":
		return validHistoryEventValidated(e.Payload)
	case "message":
		var m struct {
			Role   string            `json:"role"`
			Blocks []json.RawMessage `json:"blocks"`
		}
		if e.MessageID == "" || !decodeValidated(e.Payload, &m) || m.Role == "" || m.Blocks == nil || len(m.Blocks) > 4096 {
			return false
		}
		if e.NativeOwner != nil && ((m.Role != "assistant" && m.Role != "tool") || (e.Role != "" && e.Role != m.Role) || (e.Partial != nil && (m.Role != "assistant" || len(m.Blocks) == 0))) {
			return false
		}
		for _, b := range m.Blocks {
			if !validBlockValidated(b, nil) {
				return false
			}
		}
		return true
	case "delta":
		var d struct {
			Type            string          `json:"type"`
			BlockID         *int            `json:"block_id"`
			Kind            string          `json:"kind"`
			ToolID          string          `json:"tool_id"`
			Name            string          `json:"name"`
			Text            *string         `json:"text_delta"`
			Arguments       *string         `json:"tool_args_delta"`
			Signature       *string         `json:"signature_delta"`
			MessageGroup    json.RawMessage `json:"message_group"`
			ThinkingID      json.RawMessage `json:"thinking_id"`
			Encrypted       json.RawMessage `json:"encrypted_content"`
			Redacted        *string         `json:"redacted_content"`
			Namespace       string          `json:"namespace"`
			Input           json.RawMessage `json:"input"`
			StopReason      string          `json:"stop_reason"`
			RawStopReason   string          `json:"raw_stop_reason"`
			Refusal         json.RawMessage `json:"refusal"`
			UsageIn         *int64          `json:"usage_in"`
			UsageOut        *int64          `json:"usage_out"`
			UsageCacheRead  *int64          `json:"usage_cache_read"`
			UsageCacheWrite *int64          `json:"usage_cache_write"`
			UsageReasoning  *int64          `json:"usage_reasoning"`
			Error           string          `json:"error_message"`
		}
		if e.MessageID == "" || e.Role == "" || !decodeValidated(e.Payload, &d) || (d.RawStopReason != "" && d.Type != "TURN_STOP") {
			return false
		}
		if d.Refusal != nil && (d.Type != "TURN_STOP" || (!bytes.Equal(bytes.TrimSpace(d.Refusal), []byte("null")) && (d.StopReason != "content_filter" || !validRefusalDetailsValidated(d.Refusal)))) {
			return false
		}
		if d.MessageGroup != nil {
			var group int
			if !decodeValidated(d.MessageGroup, &group) || group < 1 || group > 4096 || d.Type != "BLOCK_START" || d.Kind != "text" {
				return false
			}
		}
		if (d.ThinkingID != nil || d.Encrypted != nil) &&
			(d.Kind != "thinking" || (d.Type != "BLOCK_START" && d.Type != "BLOCK_DELTA")) {
			return false
		}
		for _, value := range []json.RawMessage{d.ThinkingID, d.Encrypted} {
			if value != nil {
				var text string
				if !decodeValidated(value, &text) {
					return false
				}
			}
		}
		switch d.Type {
		case "TURN_START", "TURN_STOP", "ERROR":
			return (d.UsageIn == nil || *d.UsageIn >= 0) && (d.UsageOut == nil || *d.UsageOut >= 0) &&
				(d.UsageCacheRead == nil || *d.UsageCacheRead >= 0) &&
				(d.UsageCacheWrite == nil || *d.UsageCacheWrite >= 0) &&
				(d.UsageReasoning == nil || *d.UsageReasoning >= 0)
		case "BLOCK_START", "BLOCK_DELTA", "BLOCK_STOP":
			if d.BlockID == nil || *d.BlockID < 0 || *d.BlockID > 4095 || (d.Kind != "text" && d.Kind != "thinking" && d.Kind != "tool_use") {
				return false
			}
			if d.Type == "BLOCK_START" && d.Kind == "tool_use" && (d.ToolID == "" || d.Name == "") {
				return false
			}
			if d.Signature != nil && d.Kind != "thinking" {
				return false
			}
			if d.Redacted != nil && (d.Kind != "thinking" || d.Type != "BLOCK_START") {
				return false
			}
			if d.Namespace != "" && d.Kind != "tool_use" {
				return false
			}
			if d.Input != nil {
				var input map[string]json.RawMessage
				if d.Kind != "tool_use" || d.Type != "BLOCK_START" || !decodeValidated(d.Input, &input) || input == nil {
					return false
				}
			}
			return (d.Text == nil || d.Kind == "text" || d.Kind == "thinking") && (d.Arguments == nil || (d.Kind == "tool_use" && d.Type == "BLOCK_DELTA"))
		default:
			return false
		}
	case "control_request", "control_response":
		var c map[string]json.RawMessage
		return e.RequestID != "" && e.ControlKind != "" && decodeValidated(e.Payload, &c) && c != nil
	case "native_compaction":
		var compaction struct {
			Harness string `json:"harness"`
		}
		return decodeValidated(e.Payload, &compaction) && (compaction.Harness == "codex" || compaction.Harness == "claude")
	case "native_checkpoint":
		var checkpoint struct {
			Scope    string `json:"scope"`
			Context  string `json:"context_digest"`
			Prefix   string `json:"prefix_digest"`
			Harness  string `json:"harness"`
			NativeID string `json:"native_id"`
			Claim    string `json:"claim"`
			Count    *int   `json:"message_count"`
		}
		if !decodeValidated(e.Payload, &checkpoint) || checkpoint.Count == nil || *checkpoint.Count < 1 || *checkpoint.Count > 4096 ||
			(checkpoint.Harness != "codex" && checkpoint.Harness != "claude") || len(checkpoint.NativeID) == 0 || len(checkpoint.NativeID) > 1024 ||
			len(checkpoint.Claim) != 32 || strings.Trim(checkpoint.Claim, "0123456789abcdef") != "" {
			return false
		}
		for _, digest := range []string{checkpoint.Scope, checkpoint.Context, checkpoint.Prefix} {
			if len(digest) != 64 || strings.Trim(digest, "0123456789abcdef") != "" {
				return false
			}
		}
		return true
	case "replay_proof":
		var proof struct {
			Scope   string          `json:"scope"`
			Digest  string          `json:"block_digest"`
			Wire    string          `json:"wire"`
			Binding json.RawMessage `json:"thinking_binding,omitempty"`
		}
		if !decodeValidated(e.Payload, &proof) || len(proof.Scope) != 64 || strings.Trim(proof.Scope, "0123456789abcdef") != "" ||
			len(proof.Digest) != 64 || strings.Trim(proof.Digest, "0123456789abcdef") != "" {
			return false
		}
		if proof.Wire == "responses" {
			return proof.Binding == nil
		}
		if proof.Wire != "anthropic" || proof.Binding == nil {
			return false
		}
		var value string
		if !decodeValidated(proof.Binding, &value) {
			return false
		}
		return len(value) == 198 && strings.HasPrefix(value, "ap1:") && value[68] == ':' && value[133] == ':' &&
			isLowerHex(value[4:68], 64) && isLowerHex(value[69:133], 64) && isLowerHex(value[134:], 64)
	case "projection":
		var projection struct {
			Model           string          `json:"model"`
			Boundary        string          `json:"boundary"`
			Reasoning       *int64          `json:"omitted_reasoning_blocks"`
			Opaque          *int64          `json:"omitted_opaque_state_blocks"`
			CacheControls   int64           `json:"omitted_cache_controls,omitempty"`
			History         json.RawMessage `json:"history_messages_as_text,omitempty"`
			HostContext     json.RawMessage `json:"host_context_blocks_as_text,omitempty"`
			RequestControls json.RawMessage `json:"omitted_request_controls,omitempty"`
			EmptyMessages   json.RawMessage `json:"omitted_empty_messages,omitempty"`
			ExternalTools   json.RawMessage `json:"unverified_external_tool_reports,omitempty"`
		}
		if !decodeValidated(e.Payload, &projection) {
			return false
		}
		counts := [5]int64{}
		for i, raw := range []json.RawMessage{projection.HostContext, projection.ExternalTools, projection.History, projection.RequestControls, projection.EmptyMessages} {
			if len(raw) != 0 && (bytes.Equal(bytes.TrimSpace(raw), []byte("null")) || !decodeValidated(raw, &counts[i])) {
				return false
			}
		}
		return projection.Model != "" &&
			(projection.Boundary == "request" || projection.Boundary == "response") &&
			projection.Reasoning != nil && projection.Opaque != nil &&
			*projection.Reasoning >= 0 && *projection.Reasoning <= 9007199254740991 &&
			projection.CacheControls >= 0 && projection.CacheControls <= 9007199254740991 &&
			counts[0] >= 0 && counts[0] <= 4096 &&
			counts[1] >= 0 && counts[1] <= 4096 && counts[2] >= 0 && counts[2] <= 4096 && counts[3] >= 0 && counts[3] <= 4096 && counts[4] >= 0 && counts[4] <= 4096 &&
			(*projection.Reasoning > 0 || projection.CacheControls > 0 || counts[0] > 0 || counts[1] > 0 || counts[2] > 0 || counts[3] > 0 || counts[4] > 0) &&
			*projection.Opaque >= 0 && *projection.Opaque <= *projection.Reasoning
	case "child_execution":
		var child ChildExecutionPayload
		var fields map[string]json.RawMessage
		if !decodeValidated(e.Payload, &fields) {
			return false
		}
		if binding, present := fields["learning_binding"]; present && bytes.Equal(bytes.TrimSpace(binding), []byte("null")) {
			return false
		}
		return decodeValidated(e.Payload, &child) && ValidDelegateLearningBinding(child.LearningBinding) && child.Session != "" && len(child.Session) <= 127 &&
			child.Turn != "" && len(child.Turn) <= 127 && child.Role != "" && len(child.Role) <= 127 &&
			(child.Status == "running" || child.Status == "completed" || child.Status == "failed" || child.Status == "cancelled")
	case "execution":
		var x struct {
			Status             string          `json:"status"`
			Error              string          `json:"error,omitempty"`
			VerificationProofs json.RawMessage `json:"verification_proofs,omitempty"`
		}
		if !decodeValidated(e.Payload, &x) {
			return false
		}
		if x.VerificationProofs != nil {
			var proofs []json.RawMessage
			if x.Status != "completed" || !decodeValidated(x.VerificationProofs, &proofs) || len(proofs) < 1 || len(proofs) > 8 {
				return false
			}
			for _, proof := range proofs {
				if !ValidVerificationProof(proof) {
					return false
				}
			}
		}
		return x.Status == "running" || x.Status == "completed" || x.Status == "failed" || x.Status == "cancelled"
	default:
		return false
	}
}
func decodeValidated(encoded []byte, out any) bool {
	if len(encoded) == 0 || bytes.Equal(bytes.TrimSpace(encoded), []byte("null")) {
		return false
	}
	decoder := json.NewDecoder(bytes.NewReader(encoded))
	decoder.DisallowUnknownFields()
	if decoder.Decode(out) != nil {
		return false
	}
	return decoder.Decode(new(any)) == io.EOF
}
func Decode(encoded []byte, out any) bool {
	if len(encoded) == 0 || bytes.Equal(bytes.TrimSpace(encoded), []byte("null")) {
		return false
	}
	if !ValidJSON(encoded) {
		return false
	}
	return decodeValidated(encoded, out)
}

// DecodeValidSessionEvent validates encoded as a canonical session event once
// and unmarshals the already-validated JSON into out without re-running
// ValidJSON.
func DecodeValidSessionEvent(encoded []byte, out any) bool {
	if !ValidSessionEvent(encoded) {
		return false
	}
	return json.Unmarshal(encoded, out) == nil
}
