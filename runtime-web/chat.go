package main

import (
	"bytes"
	"context"
	"encoding/json"
	"fmt"
	"io"
	"net/http"
	"os"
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

type chatProject struct {
	Name      string `json:"name"`
	Root      string `json:"root"`
	ScannedAt string `json:"scanned_at,omitempty"`
	Current   bool   `json:"current,omitempty"`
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
		decodeErr = json.NewDecoder(r.Body).Decode(&req)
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

// handleChatProjects returns indexed projects plus the webchat process cwd fallback.
func (s *server) handleChatProjects(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodGet {
		http.Error(w, `{"error":"method not allowed"}`, http.StatusMethodNotAllowed)
		return
	}

	currentRoot, err := resolveProjectRoot("")
	if err != nil {
		currentRoot = "."
	}
	projects := []chatProject{{
		Name:    projectName(currentRoot),
		Root:    currentRoot,
		Current: true,
	}}
	seen := map[string]bool{currentRoot: true}

	if s.cfg != nil {
		if resp, err := s.socketCallForRequest(r, map[string]any{"method": "index.list"}); err == nil && resp != nil {
			var payload struct {
				Projects []chatProject `json:"projects"`
			}
			if raw, ok := resp["projects"]; ok && json.Unmarshal(raw, &payload.Projects) == nil {
				for _, project := range payload.Projects {
					root, err := resolveProjectRoot(project.Root)
					if err != nil || seen[root] {
						continue
					}
					project.Root = root
					if project.Name == "" {
						project.Name = projectName(root)
					}
					projects = append(projects, project)
					seen[root] = true
				}
			}
		}
	}

	w.Header().Set("Content-Type", "application/json")
	_ = json.NewEncoder(w).Encode(map[string]any{
		"current_root": currentRoot,
		"projects":     projects,
	})
}

func projectName(root string) string {
	name := filepath.Base(root)
	if name == "." || name == string(filepath.Separator) || name == "" {
		return root
	}
	return name
}

func resolveProjectRoot(raw string) (string, error) {
	root := strings.TrimSpace(raw)
	if root == "" {
		cwd, err := os.Getwd()
		if err != nil {
			return "", fmt.Errorf("failed to resolve working directory")
		}
		root = cwd
	}
	if !filepath.IsAbs(root) {
		return "", fmt.Errorf("project path must be absolute")
	}
	clean := filepath.Clean(root)
	st, err := os.Stat(clean)
	if err != nil {
		return "", fmt.Errorf("project path is not accessible")
	}
	if !st.IsDir() {
		return "", fmt.Errorf("project path is not a directory")
	}
	return clean, nil
}

// handleBootstrapStatus checks if .aimee-rules exists in the selected project.
func (s *server) handleBootstrapStatus(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodGet {
		http.Error(w, `{"error":"method not allowed"}`, http.StatusMethodNotAllowed)
		return
	}

	cwd, err := resolveProjectRoot(r.URL.Query().Get("cwd"))
	if err != nil {
		writeJSONError(w, http.StatusBadRequest, err.Error())
		return
	}

	_, statErr := os.Stat(filepath.Join(cwd, ".aimee-rules"))
	hasRules := statErr == nil

	w.Header().Set("Content-Type", "application/json")
	json.NewEncoder(w).Encode(map[string]any{
		"has_rules": hasRules,
		"stacks":    []any{},
	})
}

const generatedRulesContent = `# Aimee Rules

- Follow the repository's existing architecture and conventions.
- Keep changes scoped to the requested behavior.
- Run the most relevant local checks before considering work complete.
`

// handleChatInitRules creates .aimee-rules for POST /api/chat/init-rules.
func (s *server) handleChatInitRules(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		http.Error(w, `{"error":"method not allowed"}`, http.StatusMethodNotAllowed)
		return
	}

	var req struct {
		Cwd string `json:"cwd"`
	}
	_ = json.NewDecoder(r.Body).Decode(&req)

	cwd, err := resolveProjectRoot(req.Cwd)
	if err != nil {
		writeJSONError(w, http.StatusBadRequest, err.Error())
		return
	}
	rulesPath := filepath.Join(cwd, ".aimee-rules")
	created := false

	file, err := os.OpenFile(rulesPath, os.O_WRONLY|os.O_CREATE|os.O_EXCL, 0644)
	if err == nil {
		if _, err = file.WriteString(generatedRulesContent); err != nil {
			_ = file.Close()
			writeJSONError(w, http.StatusInternalServerError, "failed to write .aimee-rules")
			return
		}
		if err = file.Close(); err != nil {
			writeJSONError(w, http.StatusInternalServerError, "failed to close .aimee-rules")
			return
		}
		created = true
	} else if !os.IsExist(err) {
		writeJSONError(w, http.StatusInternalServerError, "failed to create .aimee-rules")
		return
	}

	w.Header().Set("Content-Type", "application/json")
	_ = json.NewEncoder(w).Encode(map[string]any{
		"ok":             true,
		"status":         "ok",
		"created":        created,
		"already_exists": !created,
	})
}

// handleChatSkills returns an empty skills list.
func (s *server) handleChatSkills(w http.ResponseWriter, r *http.Request) {
	w.Header().Set("Content-Type", "application/json")
	fmt.Fprintf(w, `[]`)
}

// handleChatSkill handles POST /api/chat/skill.
func (s *server) handleChatSkill(w http.ResponseWriter, r *http.Request) {
	w.Header().Set("Content-Type", "application/json")
	fmt.Fprintf(w, `{"status":"ok"}`)
}

// handleChatPromptTier handles GET/POST /api/chat/prompt-tier.
func (s *server) handleChatPromptTier(w http.ResponseWriter, r *http.Request) {
	w.Header().Set("Content-Type", "application/json")
	if r.Method == http.MethodGet {
		fmt.Fprintf(w, `{"tier":"standard"}`)
		return
	}
	fmt.Fprintf(w, `{"status":"ok","tier":"standard"}`)
}

// handleChatClear handles POST /api/chat/clear.
func (s *server) handleChatClear(w http.ResponseWriter, r *http.Request) {
	w.Header().Set("Content-Type", "application/json")
	fmt.Fprintf(w, `{"status":"ok"}`)
}

// handleChatCancel requests an exact turn stop. It never submits user text.
func (s *server) handleChatCancel(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}
	if !sameOriginRequest(r) {
		http.Error(w, "cross-origin cancellation refused", http.StatusForbidden)
		return
	}
	if currentUser(r) == "" {
		http.Error(w, "authentication required", http.StatusUnauthorized)
		return
	}
	body, err := io.ReadAll(http.MaxBytesReader(w, r.Body, 4096))
	if err != nil || !canonical.ValidJSON(body) {
		http.Error(w, "invalid cancellation frame", http.StatusBadRequest)
		return
	}
	var req struct {
		SessionID string `json:"session_id"`
		TurnID    string `json:"turn_id"`
	}
	decoder := json.NewDecoder(bytes.NewReader(body))
	decoder.DisallowUnknownFields()
	if err := decoder.Decode(&req); err != nil || req.SessionID == "" || len(req.SessionID) > 128 || req.TurnID == "" || len(req.TurnID) > 128 {
		http.Error(w, "exact session_id and turn_id required", http.StatusBadRequest)
		return
	}
	status, data, err := s.v1RequestWebuser(r.Context(), currentUser(r), http.MethodPost, "/v1/chat/graceful_cancel", body)
	if err != nil {
		http.Error(w, "cancellation service unavailable", http.StatusBadGateway)
		return
	}
	w.Header().Set("Content-Type", "application/json")
	w.WriteHeader(status)
	w.Write(data)
}

// handleChatInterrupt handles POST /api/chat/interrupt: stop the in-flight turn
// for a session and queue a steering message the server auto-continues as the
// next turn (streamed to the session's /events). The reply is small JSON
// ({interrupted:bool}); the steered turn itself arrives on the events stream.
func (s *server) handleChatInterrupt(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		http.Error(w, `{"error":"method not allowed"}`, http.StatusMethodNotAllowed)
		return
	}
	var req struct {
		AimeeSessionID string          `json:"aimee_session_id"`
		Message        json.RawMessage `json:"message"`
	}
	raw, err := io.ReadAll(http.MaxBytesReader(w, r.Body, 1<<20))
	var message canonical.Message
	if err != nil || !canonical.Decode(raw, &req) || req.AimeeSessionID == "" || !canonical.ValidMessage(req.Message) || !canonical.Decode(req.Message, &message) || message.Role != "user" || len(message.Blocks) == 0 {
		http.Error(w, "canonical user message and aimee_session_id required", http.StatusBadRequest)
		return
	}
	for _, block := range message.Blocks {
		if block.Type != "text" && block.Type != "image" && block.Type != "document" {
			http.Error(w, "unsupported user content", http.StatusBadRequest)
			return
		}
	}
	body, _ := json.Marshal(req)
	st, data, err := s.v1RequestWebuser(r.Context(), currentUser(r), http.MethodPost,
		"/v1/chat/interrupt", body)
	if err != nil {
		http.Error(w, fmt.Sprintf(`{"error":%q}`, err.Error()), http.StatusBadGateway)
		return
	}
	w.Header().Set("Content-Type", "application/json")
	w.WriteHeader(st)
	w.Write(data)
}

// handleChatThreads is a stub for GET /api/chat/threads (in-tab conversation
// branching — a separate, not-yet-implemented feature). It returns the empty
// shape the SPA's ThreadBar expects. The per-user persisted tab list lives at
// GET /api/chat/sessions (handleChatSessionsList), not here.
func (s *server) handleChatThreads(w http.ResponseWriter, r *http.Request) {
	w.Header().Set("Content-Type", "application/json")
	fmt.Fprintf(w, `{"threads":[],"active_id":0,"capabilities":{"branching":false}}`)
}

// notImplementedMutation answers a chat mutation that is not built yet.
//
// These three used to return {"status":"ok"} unconditionally. The SPA ships the
// controls that call them — "Rewind to here", "Rewinding…", "Branch from current
// point" — so a user clicked Rewind, watched the pending state resolve to
// success, and nothing had happened to their conversation. The SPA even carries
// a "Rewind failed" branch that could never fire, because the stub always
// claimed to have worked.
//
// 501 is the honest answer for a route that exists but does nothing, and it
// lights up the error path the UI already has. Silently reporting success on a
// mutation the user can see is worse than an error: it costs them trust in every
// other operation that DOES work.
func notImplementedMutation(w http.ResponseWriter, feature string) {
	w.Header().Set("Content-Type", "application/json")
	w.WriteHeader(http.StatusNotImplemented)
	fmt.Fprintf(w, `{"error":%q}`, feature+" is not implemented yet")
}

// handleChatBranch is a stub for POST /api/chat/branch.
func (s *server) handleChatBranch(w http.ResponseWriter, r *http.Request) {
	notImplementedMutation(w, "conversation branching")
}

// handleChatSwitchThread is a stub for POST /api/chat/switch-thread.
func (s *server) handleChatSwitchThread(w http.ResponseWriter, r *http.Request) {
	notImplementedMutation(w, "switching threads")
}

// handleChatRewind is a stub for POST /api/chat/rewind.
func (s *server) handleChatRewind(w http.ResponseWriter, r *http.Request) {
	notImplementedMutation(w, "conversation rewind")
}

// requireAuth validates either trusted loopback proxy headers (when configured,
// fail-closed) or the signed session cookie. For API paths it returns 401 JSON;
// for page paths it redirects to /login (or returns 401 when trusted proxy auth
// is required).
func (s *server) requireAuth(h http.HandlerFunc) http.HandlerFunc {
	return func(w http.ResponseWriter, r *http.Request) {
		if s.trustedProxy != nil {
			username, ok := s.trustedProxy.Authenticate(r)
			if !ok {
				w.Header().Set("Content-Type", "application/json")
				w.WriteHeader(http.StatusUnauthorized)
				fmt.Fprintf(w, `{"error":"trusted proxy authentication required"}`)
				return
			}
			h(w, withUser(r, username))
			return
		}
		var username string
		cookie, err := r.Cookie("session")
		if err == nil {
			username, err = s.sessions.ValidateSession(cookie.Value)
		}
		if err != nil {
			if isAPIPath(r.URL.Path) {
				w.Header().Set("Content-Type", "application/json")
				w.WriteHeader(http.StatusUnauthorized)
				fmt.Fprintf(w, `{"error":"authentication required"}`)
				return
			}
			http.Redirect(w, r, s.cfg.withBasePath("/login"), http.StatusFound)
			return
		}
		// Carry the validated username so handlers can scope persistence
		// (chat sessions) to the logged-in user.
		h(w, withUser(r, username))
	}
}

// requireAuthMiddleware wraps an http.Handler.
func (s *server) requireAuthMiddleware(next http.Handler) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		s.requireAuth(next.ServeHTTP)(w, r)
	})
}

func isAPIPath(path string) bool {
	return len(path) >= 4 && path[:4] == "/api"
}

// handleMe returns the authenticated identity used to scope chat persistence
// and browser-cache ownership. requireAuth injects this trusted value.
func (s *server) handleMe(w http.ResponseWriter, r *http.Request) {
	w.Header().Set("Content-Type", "application/json")
	json.NewEncoder(w).Encode(map[string]string{"username": currentUser(r)})
}

// A browser decision is forwarded with the verified webuser identity. Runtime
// owns pending IDs and checks the session/turn owner again before enqueueing it.
func (s *server) handleChatControlReply(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}
	if !sameOriginRequest(r) {
		http.Error(w, "cross-origin control reply refused", http.StatusForbidden)
		return
	}
	if currentUser(r) == "" {
		http.Error(w, "authentication required", http.StatusUnauthorized)
		return
	}
	body, err := io.ReadAll(http.MaxBytesReader(w, r.Body, 128<<10))
	if err != nil || !canonical.ValidJSON(body) {
		http.Error(w, "invalid control reply frame", http.StatusBadRequest)
		return
	}
	var req struct {
		SessionID string          `json:"session_id"`
		RequestID string          `json:"request_id"`
		Reply     json.RawMessage `json:"reply"`
	}
	decoder := json.NewDecoder(bytes.NewReader(body))
	decoder.DisallowUnknownFields()
	if err := decoder.Decode(&req); err != nil || req.SessionID == "" || req.RequestID == "" || len(req.Reply) == 0 {
		http.Error(w, "session_id, request_id and reply required", http.StatusBadRequest)
		return
	}
	// Preserve the validated frame, including opaque answer numbers and Unicode.
	// The canonical runtime owner validates its pending control schema; this
	// transport must not collapse duplicate keys or discard trailing documents.
	status, data, err := s.v1RequestWebuser(r.Context(), currentUser(r), http.MethodPost, "/v1/chat/control-reply", body)
	if err != nil {
		http.Error(w, "control reply service unavailable", http.StatusBadGateway)
		return
	}
	w.Header().Set("Content-Type", "application/json")
	w.WriteHeader(status)
	w.Write(data)
}
