package ir

import (
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"unicode/utf8"
)

func isLowerHex(s string, n int) bool {
	if len(s) != n {
		return false
	}
	for i := 0; i < len(s); i++ {
		c := s[i]
		if !((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')) {
			return false
		}
	}
	return true
}

// ToolSource is opaque host provenance, never provider input or memory policy.
type ToolSource struct {
	SchemaVersion int    `json:"schema_version"`
	Owner         string `json:"owner"`
	VisibleSHA256 string `json:"visible_sha256"`
	Receipt       string `json:"receipt"`
}

func ValidToolSource(raw, content json.RawMessage) bool {
	if !ValidJSON(raw) || !ValidJSON(content) {
		return false
	}
	return validToolSourceValidated(raw, content)
}

func validToolSourceValidated(raw, content json.RawMessage) bool {
	var fields map[string]json.RawMessage
	var source ToolSource
	var visible string
	if !decodeValidated(raw, &fields) || len(fields) != 4 || !decodeValidated(raw, &source) || !decodeValidated(content, &visible) || source.SchemaVersion != 1 || !ValidInputOperationUUID(source.Owner) || !isLowerHex(source.VisibleSHA256, 64) || len(source.Receipt) == 0 || len(source.Receipt) > 524288 || !utf8.ValidString(source.Receipt) || !ValidJSON([]byte(source.Receipt)) {
		return false
	}
	digest := sha256.Sum256([]byte(visible))
	return source.VisibleSHA256 == hex.EncodeToString(digest[:])
}
func MessageHasToolSources(raw json.RawMessage) bool {
	var message Message
	if !Decode(raw, &message) {
		return false
	}
	for _, block := range message.Blocks {
		if block.ToolSource != nil {
			return true
		}
	}
	return false
}
func EventHasToolSources(raw json.RawMessage) bool {
	var event struct {
		Kind    string          `json:"kind"`
		Payload json.RawMessage `json:"payload"`
	}
	if json.Unmarshal(raw, &event) != nil {
		return false
	}
	switch event.Kind {
	case "message":
		return MessageHasToolSources(event.Payload)
	case "history":
		var history HistoryEvent
		if Decode(event.Payload, &history) {
			return MessageHasToolSources(history.Message)
		}
	}
	return false
}
