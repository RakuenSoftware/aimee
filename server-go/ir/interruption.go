package ir

import (
	"encoding/json"
	"strconv"
	"strings"
)

// ToolInterruption is a host lifecycle observation, not an execution result.
// Schema admission grants neither source custody nor retry authorization.
type ToolInterruptionSource struct {
	Session    string `json:"session_id"`
	Turn       string `json:"turn_id"`
	Sequence   string `json:"sequence"`
	EventID    string `json:"event_id"`
	Actor      string `json:"actor"`
	MessageID  string `json:"message_id"`
	BlockIndex int    `json:"block_index"`
	ToolID     string `json:"tool_id"`
	Name       string `json:"name"`
}
type ToolInterruptionOwner struct {
	OperatorCancel string `json:"operator_cancel_event_id,omitempty"`
	Owner          string `json:"owner_id,omitempty"`
	Binding        string `json:"binding_sha256,omitempty"`
	Epoch          string `json:"epoch,omitempty"`
	Containment    string `json:"containment_sha256,omitempty"`
}
type ToolInterruption struct {
	Version  int                    `json:"version"`
	Source   ToolInterruptionSource `json:"source"`
	Owner    ToolInterruptionOwner  `json:"owner"`
	Terminal string                 `json:"terminal_sequence"`
	Outcome  string                 `json:"outcome"`
	Retry    string                 `json:"retry"`
}

const ToolInterruptionDomain = "native-interruption"
const ToolInterruptionText = "The host lost this tool's completion result. Its effects are unknown; interruption does not prove that it failed or was cancelled. Do not repeat an effect without explicit user authorization."

func isLowerHex(v string, n int) bool {
	if len(v) != n {
		return false
	}
	for i := 0; i < len(v); i++ {
		c := v[i]
		if !((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')) {
			return false
		}
	}
	return true
}

func ValidToolInterruption(raw []byte) bool {
	if len(raw) > 8192 {
		return false
	}
	var wire struct {
		Version  int `json:"version"`
		Source   struct {
			Session    string `json:"session_id"`
			Turn       string `json:"turn_id"`
			Sequence   string `json:"sequence"`
			EventID    string `json:"event_id"`
			Actor      string `json:"actor"`
			MessageID  string `json:"message_id"`
			BlockIndex *int   `json:"block_index"`
			ToolID     string `json:"tool_id"`
			Name       string `json:"name"`
		} `json:"source"`
		Owner struct {
			OperatorCancel *string `json:"operator_cancel_event_id"`
			Owner          *string `json:"owner_id"`
			Binding        *string `json:"binding_sha256"`
			Epoch          *string `json:"epoch"`
			Containment    *string `json:"containment_sha256"`
		} `json:"owner"`
		Terminal string `json:"terminal_sequence"`
		Outcome  string `json:"outcome"`
		Retry    string `json:"retry"`
	}
	if !Decode(raw, &wire) || wire.Version != 1 || wire.Outcome != "unknown" || wire.Retry != "explicit_permission_required" || wire.Source.BlockIndex == nil {
		return false
	}
	positive := func(v string) bool {
		n, e := strconv.ParseUint(v, 10, 63)
		return e == nil && n > 0 && strconv.FormatUint(n, 10) == v
	}
	text := func(v string, max int) bool { return v != "" && len(v) <= max && !strings.ContainsRune(v, 0) }
	s := wire.Source
	o := wire.Owner
	actorLimit := 128
	ownerValid := false
	if o.OperatorCancel == nil && o.Owner != nil && o.Binding != nil && o.Epoch != nil && o.Containment != nil {
		ownerValid = isLowerHex(*o.Owner, 32) && isLowerHex(*o.Binding, 64) && isLowerHex(*o.Containment, 64) && (*o.Epoch == "0" || isLowerHex(*o.Epoch, 32))
	} else if o.OperatorCancel != nil && o.Owner == nil && o.Binding == nil && o.Epoch == nil && o.Containment == nil && *o.OperatorCancel == "operator-cancel:"+s.Turn {
		ownerValid = true
		actorLimit = 159
	}
	return positive(s.Sequence) && positive(wire.Terminal) && text(s.Session, 128) && text(s.Turn, 128) && text(s.EventID, 1024) && text(s.Actor, actorLimit) && text(s.MessageID, 1024) && *s.BlockIndex >= 0 && *s.BlockIndex < 4096 && text(s.ToolID, 1024) && text(s.Name, 1024) && ownerValid
}

// InterruptionMessage is a model-facing report that a result is unavailable,
// never a fabricated effect receipt. Its reserved context must be admitted only
// with the authenticated durable lifecycle sidecar by host native consumers.
func InterruptionMessage(r ToolInterruption, receiptID string) Message {
	text, _ := json.Marshal(ToolInterruptionText)
	yes := true
	return Message{Role: "tool", Blocks: []Block{{Type: "tool_result", ToolID: r.Source.ToolID, Content: text, IsError: &yes, Context: &Context{Origin: 1, Authority: 0, Trust: 4, Sensitivity: 1, ModelVisible: true, RevisionDomain: ToolInterruptionDomain, RevisionScope: receiptID}}}}
}

// InterruptionMessageJSON emits every C canonical context member, including
// diagnostic authority zero and revision epoch zero; the ordinary optional
// Context struct's omitempty tags are not a lossless cross-language encoder.
func InterruptionMessageJSON(r ToolInterruption, receiptID string) (json.RawMessage, error) {
	return json.Marshal(map[string]any{"role": "tool", "blocks": []any{map[string]any{"type": "tool_result", "tool_id": r.Source.ToolID, "content": ToolInterruptionText, "is_error": true, "context": map[string]any{"origin": 1, "authority": 0, "trust": 4, "sensitivity": 1, "model_visible": true, "revision_domain": ToolInterruptionDomain, "revision_scope": receiptID, "revision_epoch": "0"}}}})
}

// NativeExecutionOwner is host-only producer custody on an actual native
// message. It is not accepted from ordinary/provider ingress, even with a valid
// shape. Partial snapshots contain a closed contiguous prefix, never open calls.
type NativeExecutionOwner struct {
	Version int    `json:"version"`
	Harness string `json:"harness"`
	ToolInterruptionOwner
}

func ValidNativeExecutionOwner(raw []byte) bool {
	if len(raw) > 2048 {
		return false
	}
	var wire struct {
		Version        *int    `json:"version"`
		Harness        *string `json:"harness"`
		OperatorCancel *string `json:"operator_cancel_event_id"`
		Owner          *string `json:"owner_id"`
		Binding        *string `json:"binding_sha256"`
		Epoch          *string `json:"epoch"`
		Containment    *string `json:"containment_sha256"`
	}
	if !Decode(raw, &wire) || wire.OperatorCancel != nil || wire.Version == nil || *wire.Version != 1 ||
		wire.Harness == nil || (*wire.Harness != "codex" && *wire.Harness != "claude") ||
		wire.Owner == nil || wire.Binding == nil || wire.Epoch == nil || wire.Containment == nil {
		return false
	}
	return isLowerHex(*wire.Owner, 32) && isLowerHex(*wire.Binding, 64) && isLowerHex(*wire.Containment, 64) && (*wire.Epoch == "0" || isLowerHex(*wire.Epoch, 32))
}
