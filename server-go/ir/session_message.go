package ir

import (
	"bytes"
	"encoding/json"
	"io"
	"strings"
	"unicode/utf8"
)

func irBlockKind(kind string) bool {
	switch kind {
	case "text", "thinking", "tool_use", "tool_result", "image", "document":
		return true
	default:
		return false
	}
}
var irBlockAllowedFields = map[string]map[string]bool{
	"text":        {"type": true, "cache_control": true, "cache_ttl": true, "message_group": true, "context": true, "text": true, "input_attachment": true},
	"thinking":    {"type": true, "cache_control": true, "cache_ttl": true, "message_group": true, "context": true, "text": true, "signature": true, "thinking_binding": true, "redacted_content": true, "thinking_id": true, "encrypted_content": true},
	"tool_use":    {"type": true, "cache_control": true, "cache_ttl": true, "message_group": true, "context": true, "tool_id": true, "name": true, "namespace": true, "input": true},
	"tool_result": {"type": true, "cache_control": true, "cache_ttl": true, "message_group": true, "context": true, "tool_id": true, "content": true, "is_error": true, "tool_source": true},
	"image":       {"type": true, "cache_control": true, "cache_ttl": true, "message_group": true, "context": true, "media_type": true, "media_ref": true},
	"document":    {"type": true, "cache_control": true, "cache_ttl": true, "message_group": true, "context": true, "media_type": true, "media_ref": true},
}

var irBlockStringFields = [...]string{
	"type", "text", "signature", "thinking_binding", "redacted_content",
	"thinking_id", "encrypted_content", "cache_control", "cache_ttl",
	"tool_id", "name", "namespace", "media_type", "media_ref",
}

func validThinkingBinding(value string) bool {
	if len(value) != 198 || value[:4] != "ap1:" || value[68] != ':' || value[133] != ':' {
		return false
	}
	for i := 4; i < len(value); i++ {
		if i != 68 && i != 133 && !(value[i] >= '0' && value[i] <= '9' || value[i] >= 'a' && value[i] <= 'f') {
			return false
		}
	}
	return true
}

func noNULPtr(s *string) bool {
	return s == nil || !strings.ContainsRune(*s, 0)
}

func validTypedBlock(b Block) bool {
	if !irBlockKind(b.Type) || (b.MessageGroup != nil && (*b.MessageGroup < 1 || *b.MessageGroup > 4096)) {
		return false
	}
	if !b.Context.Valid() || !noNULPtr(b.CacheControl) || !noNULPtr(b.CacheTTL) {
		return false
	}
	switch b.Type {
	case "text":
		if b.Text == nil || strings.ContainsRune(*b.Text, 0) ||
			b.ToolSource != nil || b.Signature != nil || b.ThinkingBinding != nil ||
			b.RedactedContent != nil || b.ThinkingID != nil || b.EncryptedContent != nil ||
			b.ToolID != "" || b.Name != "" || b.Namespace != "" ||
			len(b.Input) > 0 || len(b.Content) > 0 || b.IsError != nil ||
			b.MediaType != "" || b.MediaRef != "" {
			return false
		}
		if b.InputAttachment != nil && !validInputAttachmentStruct(b.InputAttachment, *b.Text) {
			return false
		}
		return true
	case "thinking":
		if b.Text == nil || strings.ContainsRune(*b.Text, 0) ||
			!noNULPtr(b.Signature) || !noNULPtr(b.RedactedContent) ||
			!noNULPtr(b.ThinkingID) || !noNULPtr(b.EncryptedContent) ||
			b.InputAttachment != nil || b.ToolSource != nil ||
			b.ToolID != "" || b.Name != "" || b.Namespace != "" ||
			len(b.Input) > 0 || len(b.Content) > 0 || b.IsError != nil ||
			b.MediaType != "" || b.MediaRef != "" {
			return false
		}
		if b.ThinkingBinding != nil && !validThinkingBinding(*b.ThinkingBinding) {
			return false
		}
		return true
	case "tool_use":
		if b.ToolID == "" || b.Name == "" ||
			strings.ContainsRune(b.ToolID, 0) || strings.ContainsRune(b.Name, 0) || strings.ContainsRune(b.Namespace, 0) ||
			b.InputAttachment != nil || b.ToolSource != nil || b.Text != nil ||
			b.Signature != nil || b.ThinkingBinding != nil || b.RedactedContent != nil ||
			b.ThinkingID != nil || b.EncryptedContent != nil ||
			len(b.Content) > 0 || b.IsError != nil ||
			b.MediaType != "" || b.MediaRef != "" {
			return false
		}
		return len(b.Input) == 0 || ValidJSON(b.Input)
	case "tool_result":
		if b.ToolID == "" || strings.ContainsRune(b.ToolID, 0) ||
			b.InputAttachment != nil || b.Text != nil ||
			b.Signature != nil || b.ThinkingBinding != nil || b.RedactedContent != nil ||
			b.ThinkingID != nil || b.EncryptedContent != nil ||
			b.Name != "" || b.Namespace != "" || len(b.Input) > 0 ||
			b.MediaType != "" || b.MediaRef != "" {
			return false
		}
		if len(b.Content) > 0 && !ValidJSON(b.Content) {
			return false
		}
		if b.ToolSource != nil && !validToolSourceStruct(b.ToolSource, b.Content) {
			return false
		}
		return true
	case "image", "document":
		if b.MediaRef == "" || strings.ContainsRune(b.MediaType, 0) || strings.ContainsRune(b.MediaRef, 0) ||
			b.InputAttachment != nil || b.ToolSource != nil || b.Text != nil ||
			b.Signature != nil || b.ThinkingBinding != nil || b.RedactedContent != nil ||
			b.ThinkingID != nil || b.EncryptedContent != nil ||
			b.ToolID != "" || b.Name != "" || b.Namespace != "" ||
			len(b.Input) > 0 || len(b.Content) > 0 || b.IsError != nil {
			return false
		}
		return true
	default:
		return false
	}
}

func ValidBlock(encoded []byte) bool {
	if !ValidJSON(encoded) {
		return false
	}
	return validBlockValidated(encoded, nil)
}
func validBlockValidated(encoded []byte, parsed *Block) bool {
	var b Block
	if parsed != nil {
		b = *parsed
	} else if !decodeValidated(encoded, &b) {
		return false
	}
	var fields map[string]json.RawMessage
	if !decodeValidated(encoded, &fields) {
		return false
	}
	return validBlockFields(fields, &b)
}
func validBlockFields(fields map[string]json.RawMessage, b *Block) bool {
	if b == nil || !irBlockKind(b.Type) || (b.MessageGroup != nil && (*b.MessageGroup < 1 || *b.MessageGroup > 4096)) {
		return false
	}
	allowed := irBlockAllowedFields[b.Type]
	for key := range fields {
		if !allowed[key] {
			return false
		}
	}
	for _, key := range irBlockStringFields {
		if value := fields[key]; value != nil {
			var text string
			if !decodeValidated(value, &text) {
				return false
			}
		}
	}
	if raw := fields["context"]; raw != nil && bytes.Equal(bytes.TrimSpace(raw), []byte("null")) {
		return false
	}
	if raw := fields["message_group"]; raw != nil {
		var group int
		if !decodeValidated(raw, &group) {
			return false
		}
	}
	if raw := fields["is_error"]; raw != nil {
		var value bool
		if !decodeValidated(raw, &value) {
			return false
		}
	}

	if raw, present := fields["input_attachment"]; present {
		if b.InputAttachment == nil || bytes.Equal(bytes.TrimSpace(raw), []byte("null")) || b.Type != "text" || b.Text == nil || !validInputAttachmentValidated(raw, *b.Text) {
			return false
		}
	}
	if raw, present := fields["tool_source"]; present {
		if b.ToolSource == nil || bytes.Equal(bytes.TrimSpace(raw), []byte("null")) || b.Type != "tool_result" || !validToolSourceValidated(raw, b.Content) {
			return false
		}
	}
	if b.ThinkingBinding != nil {
		if b.Type != "thinking" || !validThinkingBinding(*b.ThinkingBinding) {
			return false
		}
	}

	switch b.Type {
	case "text", "thinking":
		return b.Text != nil
	case "tool_use":
		return b.ToolID != "" && b.Name != ""
	case "tool_result":
		return b.ToolID != ""
	case "image", "document":
		return b.MediaRef != ""
	default:
		return false
	}
}

// HistoryImportReport is host migration metadata, never model content/effect evidence.
type HistoryImportReport struct {
	Version                 int    `json:"version"`
	SourceFormat            string `json:"source_format"`
	Outcome                 string `json:"outcome"`
	SourceSHA256            string `json:"source_sha256"`
	SourceSession           string `json:"source_session"`
	SourceAgent             string `json:"source_agent"`
	SourceProvider          string `json:"source_provider"`
	SourceMessages          int    `json:"source_messages"`
	ImportedMessages        int    `json:"imported_messages"`
	RemovedThinkingBindings int    `json:"removed_thinking_bindings"`
	ToolStructure           string `json:"tool_structure"`
	ArchiveChunks           int    `json:"archive_chunks"`
}

func ValidHistoryImportReport(r *HistoryImportReport) bool {
	if r == nil || r.Version != 1 || len(r.SourceSHA256) != 64 || strings.Trim(r.SourceSHA256, "0123456789abcdef") != "" || r.SourceSession == "" || len(r.SourceSession) >= 128 || len(r.SourceAgent) >= 64 || len(r.SourceProvider) >= 64 || r.SourceMessages < 0 || r.SourceMessages > 16777216 || r.ImportedMessages < 0 || r.ImportedMessages > 16777216 || r.RemovedThinkingBindings < 0 || r.RemovedThinkingBindings > 16777216 || r.ArchiveChunks < 0 || r.ArchiveChunks > 4096 {
		return false
	}
	for _, v := range []string{r.SourceSession, r.SourceAgent, r.SourceProvider} {
		if strings.ContainsRune(v, 0) || !utf8.ValidString(v) {
			return false
		}
	}
	switch r.SourceFormat {
	case "canonical", "anthropic", "openai_chat", "responses", "tmux_text", "unknown":
	default:
		return false
	}
	switch r.Outcome {
	case "exact":
		return r.SourceFormat == "canonical" && r.SourceMessages == r.ImportedMessages && r.RemovedThinkingBindings == 0 && r.ToolStructure == "preserved" && r.ArchiveChunks == 0
	case "normalized":
		return r.SourceFormat != "tmux_text" && r.SourceFormat != "unknown" && r.ToolStructure == "preserved" && r.ArchiveChunks == 0
	case "archived":
		return r.SourceFormat == "tmux_text" && r.SourceMessages == 0 && r.ImportedMessages == 0 && r.RemovedThinkingBindings == 0 && r.ToolStructure == "unrecoverable" && r.ArchiveChunks > 0
	case "refused":
		return r.ImportedMessages == 0 && r.ToolStructure == "unrecoverable" && r.ArchiveChunks == 0
	}
	return false
}

func DecodeHistoryImportReport(raw json.RawMessage, r *HistoryImportReport) bool {
	if !ValidJSON(raw) {
		return false
	}
	return decodeHistoryImportReportValidated(raw, r)
}

func decodeHistoryImportReportValidated(raw json.RawMessage, r *HistoryImportReport) bool {
	var fields map[string]json.RawMessage
	if !decodeValidated(raw, &fields) || len(fields) != 12 {
		return false
	}
	for _, v := range fields {
		if bytes.Equal(bytes.TrimSpace(v), []byte("null")) {
			return false
		}
	}
	return decodeValidated(raw, r) && ValidHistoryImportReport(r)
}

type HistoryMessageFragment struct {
	MessageIndex  int    `json:"message_index"`
	PartIndex     int    `json:"part_index"`
	PartCount     int    `json:"part_count"`
	MessageSHA256 string `json:"message_sha256"`
	Text          string `json:"text"`
}

func ValidHistoryMessageFragment(f *HistoryMessageFragment) bool {
	return f != nil && f.MessageIndex >= 0 && f.MessageIndex < 16777216 && f.PartIndex >= 0 && f.PartIndex < 4096 && f.PartCount > 0 && f.PartCount <= 4096 && f.PartIndex < f.PartCount && len(f.MessageSHA256) == 64 && strings.Trim(f.MessageSHA256, "0123456789abcdef") == "" && len(f.Text) > 0 && len(f.Text) <= 65536 && utf8.ValidString(f.Text)
}

type HistoryEvent struct {
	Fragment     *HistoryMessageFragment `json:"fragment,omitempty"`
	ImportReport *HistoryImportReport    `json:"import_report,omitempty"`
	ArchiveText  *string                 `json:"archive_text,omitempty"`
	Scope        string                  `json:"scope"`
	Phase        string                  `json:"phase"`
	Index        int                     `json:"index,omitempty"`
	Count        int                     `json:"count,omitempty"`
	Message      json.RawMessage         `json:"message,omitempty"`
}

func ValidMessage(raw json.RawMessage) bool {
	if !ValidJSON(raw) {
		return false
	}
	return decodeValidMessageValidated(raw, nil)
}

// DecodeValidMessage validates raw as a canonical IR message and populates out
// in a single pass, avoiding a redundant ValidJSON + Decode scan.
func DecodeValidMessage(raw json.RawMessage, out *Message) bool {
	if out == nil || !ValidJSON(raw) {
		return false
	}
	return decodeValidMessageValidated(raw, out)
}

func validMessageValidated(raw json.RawMessage) bool {
	return decodeValidMessageValidated(raw, nil)
}

func decodeValidMessageValidated(raw json.RawMessage, out *Message) bool {
	var message struct {
		Role          string            `json:"role"`
		Blocks        []json.RawMessage `json:"blocks"`
		Boundary      bool              `json:"_compaction_boundary,omitempty"`
		ContentScalar *bool             `json:"content_scalar,omitempty"`
	}
	if !decodeValidated(raw, &message) || message.Role == "" || message.Blocks == nil || len(message.Blocks) > 4096 {
		return false
	}
	var blocks []Block
	if out != nil {
		blocks = make([]Block, 0, len(message.Blocks))
	}
	for _, block := range message.Blocks {
		var b Block
		if !decodeValidated(block, &b) || b.InputAttachment != nil && message.Role != "user" {
			return false
		}
		if !validBlockValidated(block, &b) {
			return false
		}
		if out != nil {
			blocks = append(blocks, b)
		}
	}
	if out != nil {
		contentScalar := false
		if message.ContentScalar != nil {
			contentScalar = *message.ContentScalar
		}
		*out = Message{
			ContentScalar: contentScalar,
			Role:          message.Role,
			Blocks:        blocks,
			Boundary:      message.Boundary,
		}
	}
	return true
}

func ValidHistoryEvent(raw json.RawMessage) bool {
	if !ValidJSON(raw) {
		return false
	}
	return validHistoryEventValidated(raw)
}

func validHistoryEventValidated(raw json.RawMessage) bool {
	var event HistoryEvent
	if !decodeValidated(raw, &event) || event.Scope == "" || len(event.Scope) > 128 || (event.Phase != "import_report" && event.ImportReport != nil) || (event.Phase != "archive" && event.ArchiveText != nil) || (event.Phase != "message_fragment" && event.Fragment != nil) {
		return false
	}
	switch event.Phase {
	case "message_fragment":
		if event.Index != 0 || event.Count != 0 || event.Message != nil || event.ImportReport != nil || event.ArchiveText != nil || !ValidHistoryMessageFragment(event.Fragment) {
			return false
		}
		var outer map[string]json.RawMessage
		var fields map[string]json.RawMessage
		if !decodeValidated(raw, &outer) || len(outer) != 3 || !decodeValidated(outer["fragment"], &fields) || len(fields) != 5 {
			return false
		}
		for _, v := range fields {
			if bytes.Equal(bytes.TrimSpace(v), []byte("null")) {
				return false
			}
		}
		return fields["message_index"] != nil && fields["part_index"] != nil && fields["part_count"] != nil && fields["message_sha256"] != nil && fields["text"] != nil
	case "import_report":
		var fields map[string]json.RawMessage
		var report HistoryImportReport
		if !decodeValidated(raw, &fields) || len(fields) != 3 || !decodeHistoryImportReportValidated(fields["import_report"], &report) {
			return false
		}
		return event.Index == 0 && event.Count == 0 && event.Message == nil && event.ArchiveText == nil && ValidHistoryImportReport(event.ImportReport) && (event.ImportReport.Outcome != "archived" || event.Scope == "legacy-archive")
	case "archive":
		var fields map[string]json.RawMessage
		if !decodeValidated(raw, &fields) || len(fields) != 4 || fields["index"] == nil || bytes.Equal(bytes.TrimSpace(fields["index"]), []byte("null")) {
			return false
		}
		return event.Scope == "legacy-archive" && event.Index >= 0 && event.Index < 4096 && event.Count == 0 && event.Message == nil && event.ImportReport == nil && event.ArchiveText != nil && len(*event.ArchiveText) > 0 && len(*event.ArchiveText) <= 65536 && utf8.ValidString(*event.ArchiveText)
	case "message":
		return event.Index >= 0 && event.Count == 0 && validMessageValidated(event.Message)
	case "commit":
		return event.Count >= 0 && event.Index == 0 && event.Message == nil
	default:
		return false
	}
}

// Reject duplicate member names before typed decoding, including opaque values.
// Otherwise different producers and stores can disagree on the same JSON bytes.
func uniqueJSON(encoded []byte) bool {
	decoder := json.NewDecoder(bytes.NewReader(encoded))
	decoder.UseNumber()
	var value func(int) bool
	value = func(depth int) bool {
		if depth > 512 {
			return false
		}
		token, err := decoder.Token()
		if err != nil {
			return false
		}
		delim, ok := token.(json.Delim)
		if !ok {
			return true
		}
		switch delim {
		case '{':
			names := make(map[string]bool)
			for decoder.More() {
				token, err := decoder.Token()
				name, ok := token.(string)
				if err != nil || !ok || names[name] {
					return false
				}
				names[name] = true
				if !value(depth + 1) {
					return false
				}
			}
			token, err = decoder.Token()
			return err == nil && token == json.Delim('}')
		case '[':
			for decoder.More() {
				if !value(depth + 1) {
					return false
				}
			}
			token, err = decoder.Token()
			return err == nil && token == json.Delim(']')
		default:
			return false
		}
	}
	if !value(0) {
		return false
	}
	_, err := decoder.Token()
	return err == io.EOF
}

// ValidJSON preserves opaque values while refusing spellings that native UTF-8
// strings cannot represent. In particular, replacement decoding must not turn
// an unpaired surrogate or embedded NUL into a different tool argument/key.
func ValidJSON(encoded []byte) bool {
	return utf8.Valid(encoded) && jsonScalarStrings(encoded) && uniqueJSON(encoded)
}

// ValidJSONScalarString validates UTF-8 and JSON string scalar escapes (no raw
// control chars, no \u0000, no unpaired surrogates) directly on a string without
// copying it into a []byte or running a separate json.Decoder pass.
func ValidJSONScalarString(encoded string) bool {
	if !utf8.ValidString(encoded) {
		return false
	}
	hex := func(at int) (int, bool) {
		if at+4 > len(encoded) {
			return 0, false
		}
		n := 0
		for j := at; j < at+4; j++ {
			c := encoded[j]
			n *= 16
			switch {
			case c >= '0' && c <= '9':
				n += int(c - '0')
			case c >= 'a' && c <= 'f':
				n += int(c-'a') + 10
			case c >= 'A' && c <= 'F':
				n += int(c-'A') + 10
			default:
				return 0, false
			}
		}
		return n, true
	}
	quoted := false
	for i := 0; i < len(encoded); i++ {
		c := encoded[i]
		if c == '"' {
			quoted = !quoted
			continue
		}
		if !quoted {
			continue
		}
		if c < 0x20 {
			return false
		}
		if c != '\\' {
			continue
		}
		i++
		if i >= len(encoded) {
			return false
		}
		if encoded[i] != 'u' {
			continue
		}
		code, ok := hex(i + 1)
		if !ok || code == 0 {
			return false
		}
		i += 4
		if code >= 0xd800 && code <= 0xdbff {
			if i+6 >= len(encoded) || encoded[i+1] != '\\' || encoded[i+2] != 'u' {
				return false
			}
			low, ok := hex(i + 3)
			if !ok || low < 0xdc00 || low > 0xdfff {
				return false
			}
			i += 6
		} else if code >= 0xdc00 && code <= 0xdfff {
			return false
		}
	}
	return !quoted
}
// ValidJSONScalarBytes validates UTF-8 and JSON string scalar escapes (no raw
// control chars, no \u0000, no unpaired surrogates) directly on a byte slice
// without copying it into a string or running a separate json.Decoder pass.
func ValidJSONScalarBytes(encoded []byte) bool {
	return utf8.Valid(encoded) && jsonScalarStrings(encoded)
}

func jsonScalarStrings(encoded []byte) bool {
	hex := func(at int) (int, bool) {
		if at+4 > len(encoded) {
			return 0, false
		}
		n := 0
		for _, c := range encoded[at : at+4] {
			n *= 16
			switch {
			case c >= '0' && c <= '9':
				n += int(c - '0')
			case c >= 'a' && c <= 'f':
				n += int(c-'a') + 10
			case c >= 'A' && c <= 'F':
				n += int(c-'A') + 10
			default:
				return 0, false
			}
		}
		return n, true
	}
	quoted := false
	for i := 0; i < len(encoded); i++ {
		c := encoded[i]
		if c == '"' {
			quoted = !quoted
			continue
		}
		if !quoted {
			continue
		}
		if c < 0x20 {
			return false
		}
		if c != '\\' {
			continue
		}
		i++
		if i >= len(encoded) {
			return false
		}
		if encoded[i] != 'u' {
			continue
		}
		code, ok := hex(i + 1)
		if !ok || code == 0 {
			return false
		}
		i += 4
		if code >= 0xd800 && code <= 0xdbff {
			if i+6 >= len(encoded) || encoded[i+1] != '\\' || encoded[i+2] != 'u' {
				return false
			}
			low, ok := hex(i + 3)
			if !ok || low < 0xdc00 || low > 0xdfff {
				return false
			}
			i += 6
		} else if code >= 0xdc00 && code <= 0xdfff {
			return false
		}
	}
	return !quoted
}
