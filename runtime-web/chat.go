package main

import (
	"context"
	"encoding/json"
	"fmt"
	"io"
	"net/http"
	"path/filepath"
	"strconv"
	"strings"

	canonical "github.com/RakuenSoftware/aimee/server-go/ir"
)

// pathWithin reports whether child is parent or a descendant of it (both cleaned).
func pathWithin(child, parent string) bool {
	child = filepath.Clean(child)
	parent = filepath.Clean(parent)
	return child == parent || strings.HasPrefix(child, parent+string(filepath.Separator))
}

// webuserWorkspaceRoot returns the caller's scoped workspace root (the path the
// agent's cwd must stay within), via aimee-server's /v1/workspace/projects.
func (s *server) webuserWorkspaceRoot(ctx context.Context, user string) (string, bool, error) {
	if s.cfg == nil {
		return "", s.originalInputMode, fmt.Errorf("workspace configuration unavailable")
	}
	st, data, headers, err := s.v1RequestWebuserTCapabilityHeaders(ctx, user, http.MethodGet, "/v1/workspace/projects", nil, socketCallTimeout, false)
	strict := s.originalInputMode
	if err != nil {
		return "", strict, err
	}
	values := headers.Values("X-Aimee-Original-Input")
	var mode uint32
	if len(values) == 1 && values[0] == "optional" {
		mode = 1
	}
	if len(values) == 1 && values[0] == "required" {
		mode = 2
	}
	if len(values) != 0 && mode == 0 {
		return "", true, fmt.Errorf("invalid native original input contract")
	}
	for mode > 0 {
		prior := s.originalInputContract.Load()
		if prior >= mode || s.originalInputContract.CompareAndSwap(prior, mode) {
			break
		}
	}
	required := s.originalInputContract.Load() == 2
	strict = strict || mode == 2 || required
	if (strict && mode != 2) || (mode == 0 && s.originalInputContract.Load() != 0) {
		return "", strict, fmt.Errorf("native original input contract unavailable")
	}
	if st != http.StatusOK {
		return "", strict, fmt.Errorf("workspace lookup status %d", st)
	}
	var d struct {
		Root string `json:"root"`
	}
	if json.Unmarshal(data, &d) != nil {
		return "", strict, fmt.Errorf("bad workspace response")
	}
	return d.Root, strict, nil
}

// sseWrite sends one SSE frame: "event: <type>\ndata: <json>\n\n"
func sseWrite(w http.ResponseWriter, eventType string, data any) {
	b, err := json.Marshal(data)
	if err != nil {
		return
	}
	fmt.Fprintf(w, "event: %s\ndata: %s\n\n", eventType, b)
	if f, ok := w.(http.Flusher); ok {
		f.Flush()
	}
}

// handleChatLive proxies the browser's fixed-timer poll to aimee-server's
// /v1/chat/live: the live (in-flight) turn is mirrored into a db1 row as the
// tmux pane is scraped, so the browser tails it by polling here instead of
// reconciling the per-token SSE stream client-side (which pegged a core).
// GET /api/chat/live?sid=<aimee_session_id>&since=<rev>.
func (s *server) handleChatLive(w http.ResponseWriter, r *http.Request) {
	sid := r.URL.Query().Get("sid")
	if sid == "" {
		http.Error(w, `{"error":"sid required"}`, http.StatusBadRequest)
		return
	}
	since := 0
	if v := r.URL.Query().Get("since"); v != "" {
		if n, err := strconv.Atoi(v); err == nil {
			since = n
		}
	}
	body, _ := json.Marshal(map[string]any{"session_id": sid, "since_rev": since})
	st, data, err := s.v1RequestWebuser(r.Context(), currentUser(r), http.MethodPost,
		"/v1/chat/live", body)
	if err != nil {
		http.Error(w, fmt.Sprintf(`{"error":%q}`, err.Error()), http.StatusBadGateway)
		return
	}
	w.Header().Set("Content-Type", "application/json")
	w.WriteHeader(st)
	w.Write(data)
}

// handleChatSend streams a chat response from aimee-server as SSE.
func (s *server) handleChatSend(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		http.Error(w, `{"error":"method not allowed"}`, http.StatusMethodNotAllowed)
		return
	}

	root, strictInput, rootErr := s.webuserWorkspaceRoot(r.Context(), currentUser(r))
	if rootErr != nil && (strictInput || s.originalInputMode || s.originalInputContract.Load() != 0) {
		writeJSONError(w, http.StatusServiceUnavailable, "native chat readiness unavailable")
		return
	}
	var req struct {
		OriginalInputOperationUUID json.RawMessage `json:"original_input_operation_uuid"`
		ProtectedSpans             json.RawMessage `json:"protected_spans"`
		AimeeSessionID             string          `json:"aimee_session_id"`
		Message                    json.RawMessage `json:"message"`
		ClaudeSessionID            string          `json:"claude_session_id"`
		Cwd                        string          `json:"cwd"`
		AttachID                   string          `json:"attach_id"`
	}
	var decodeErr error
	if strictInput {
		encoded, e := io.ReadAll(io.LimitReader(r.Body, (1<<20)+1))
		if e != nil || len(encoded) > 1<<20 || !canonical.ValidJSON(encoded) {
			decodeErr = fmt.Errorf("invalid bounded original input request")
		} else {
			decodeErr = json.Unmarshal(encoded, &req)
		}
	} else {
		decodeErr = decodeBoundedChatJSON(r, &req)
	}
	if decodeErr != nil {
		http.Error(w, `{"error":"bad request"}`, http.StatusBadRequest)
		return
	}
	var original *originalInputMetadata
	var legacyText string
	legacySource2 := strictInput && canonical.Decode(req.Message, &legacyText)
	if !legacySource2 && !canonical.ValidMessage(req.Message) {
		http.Error(w, `{"error":"canonical user message required"}`, http.StatusBadRequest)
		return
	}
	var message canonical.Message
	if legacySource2 {
		message.Role = "user"
		message.Blocks = []canonical.Block{{Type: "text", Text: &legacyText}}
	} else if !canonical.Decode(req.Message, &message) || message.Role != "user" || len(message.Blocks) == 0 {
		http.Error(w, `{"error":"a canonical user message is required"}`, http.StatusBadRequest)
		return
	}
	title := ""
	hasContent := false
	for _, block := range message.Blocks {
		if block.Type != "text" && block.Type != "image" && block.Type != "document" {
			http.Error(w, `{"error":"unsupported user content"}`, http.StatusBadRequest)
			return
		}
		hasContent = hasContent || block.Type != "text" || (block.Text != nil && *block.Text != "")
		if title == "" && block.Text != nil {
			title = *block.Text
		}
	}
	if !hasContent {
		http.Error(w, `{"error":"message content required"}`, http.StatusBadRequest)
		return
	}
	if strictInput {
		if len(message.Blocks) != 1 || message.Blocks[0].Type != "text" || message.Blocks[0].Text == nil || message.Blocks[0].InputAttachment != nil || message.Blocks[0].ToolSource != nil {
			writeJSONError(w, http.StatusBadRequest, "selected original-input source requires one unannotated User text block")
			return
		}
		var err error
		original, err = originalInputTransport(*message.Blocks[0].Text, req.AimeeSessionID, req.OriginalInputOperationUUID, req.ProtectedSpans)
		if err != nil {
			writeJSONError(w, http.StatusBadRequest, err.Error())
			return
		}
	}

	cwd, err := resolveProjectRoot(req.Cwd)
	if err != nil {
		http.Error(w, fmt.Sprintf(`{"error":%q}`, err.Error()), http.StatusBadRequest)
		return
	}
	// cwd containment: the agent runs server-side with file/exec tools, and cwd
	// comes from the browser — so it MUST stay within the caller's own scoped
	// workspace. The attested web user is also forwarded to aimee-server. Default to the
	// user's workspace when no project is selected; refuse anything outside it
	// (fail closed: a selected cwd we can't verify is also refused).
	if rootErr == nil && root != "" {
		if req.Cwd == "" {
			cwd = root
		} else if !pathWithin(cwd, root) {
			http.Error(w, `{"error":"project must be within your workspace"}`, http.StatusForbidden)
			return
		}
	} else if req.Cwd != "" {
		http.Error(w, `{"error":"could not verify your workspace"}`, http.StatusForbidden)
		return
	}

	username := currentUser(r)
	stableSID := strings.TrimSpace(req.AimeeSessionID)
	if stableSID == "" {
		writeJSONError(w, http.StatusBadRequest, "aimee_session_id required")
		return
	}
	if !strictInput && s.originalInputContract.Load() == 2 {
		writeJSONError(w, http.StatusServiceUnavailable, "native chat contract changed; retry this action")
		return
	}
	if s.db != nil {
		owned, exists, oerr := s.chatSessionOwned(username, stableSID)
		if oerr != nil {
			writeJSONError(w, http.StatusInternalServerError, "failed to verify session")
			return
		}
		if exists && !owned {
			writeJSONError(w, http.StatusForbidden, "session belongs to another user")
			return
		}
		initialCwd, initialTitleMessage := cwd, title
		if strictInput {
			// The source owner, not submitted raw input, owns a durable title.
			initialCwd, initialTitleMessage = "", ""
		}
		if err = s.touchChatSession(username, stableSID, initialCwd, initialTitleMessage); err != nil {
			writeJSONError(w, http.StatusInternalServerError, "failed to persist session metadata")
			return
		}
	}

	w.Header().Set("Content-Type", "text/event-stream")
	w.Header().Set("Cache-Control", "no-cache")
	w.Header().Set("X-Accel-Buffering", "no")
	w.WriteHeader(http.StatusOK)

	metadataCommitted := false
	err = chatIRHTTPInput(r.Context(), s.cfg.socketPath, username, req.Message, stableSID, cwd, req.AttachID, original, func(line []byte) error {
		if original != nil && !metadataCommitted {
			if text, ok := committedUserText(line, stableSID, original.OperationUUID); ok {
				if e := s.touchChatSession(username, stableSID, cwd, text); e != nil {
					return fmt.Errorf("failed to persist admitted session metadata")
				}
				metadataCommitted = true
			}
		}
		if _, err := w.Write([]byte("event: ir\ndata: ")); err != nil {
			return err
		}
		if _, err := w.Write(line); err != nil {
			return err
		}
		if _, err := w.Write([]byte("\n\n")); err != nil {
			return err
		}
		if flusher, ok := w.(http.Flusher); ok {
			flusher.Flush()
		}
		return nil
	})
	if err != nil && r.Context().Err() == nil {
		// Transport failures are not model content and are never persisted as IR.
		sseWrite(w, "error", map[string]string{"message": err.Error()})
	}
}
