package main

import (
	"bytes"
	"encoding/json"
	"fmt"
	"io"
	"net/http"

	canonical "github.com/RakuenSoftware/aimee/server-go/ir"
)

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
		writeJSONError(w, http.StatusMethodNotAllowed, "method not allowed")
		return
	}
	var req struct {
		AimeeSessionID string          `json:"aimee_session_id"`
		Message        json.RawMessage `json:"message"`
	}
	raw, err := io.ReadAll(http.MaxBytesReader(w, r.Body, 1<<20))
	var message canonical.Message
	if err != nil || !canonical.Decode(raw, &req) || req.AimeeSessionID == "" || !canonical.DecodeValidMessage(req.Message, &message) || message.Role != "user" || len(message.Blocks) == 0 {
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
		writeJSONError(w, http.StatusBadGateway, err.Error())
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
func notImplementedMutation(w http.ResponseWriter, feature string) {
	writeJSONError(w, http.StatusNotImplemented, feature+" is not implemented yet")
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
