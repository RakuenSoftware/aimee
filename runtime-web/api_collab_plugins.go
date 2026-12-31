package main

import (
	"encoding/json"
	"fmt"
	"net/http"
	"strconv"
)

type workflowSessionInfo struct {
	ID            int    `json:"id"`
	Template      string `json:"template"`
	Channel       string `json:"channel"`
	Status        string `json:"status"`
	CurrentPhase  int    `json:"current_phase"`
	CurrentTurn   int    `json:"current_turn"`
	PhaseCount    int    `json:"phase_count"`
	TurnsInPhase  int    `json:"turns_in_phase"`
	PhaseName     string `json:"phase_name"`
	ExpectedAgent string `json:"expected_agent"`
	ExpectedRole  string `json:"expected_role"`
	PausedReason  string `json:"paused_reason"`
	CreatedAt     string `json:"created_at"`
	UpdatedAt     string `json:"updated_at"`
	NextPrompt    string `json:"next_prompt,omitempty"`
	RecentContext string `json:"recent_context,omitempty"`
}

func (s *server) handleCollabRulesList(w http.ResponseWriter, r *http.Request) {
	s.fieldHandler("collab_rules.list", "rules", "[]")(w, r)
}

func (s *server) handleCollabRulesActive(w http.ResponseWriter, r *http.Request) {
	s.fieldHandler("collab_rules.list_active", "active", "{}")(w, r)
}

func (s *server) handleCollabRuleAction(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		writeJSONError(w, http.StatusMethodNotAllowed, "method not allowed")
		return
	}
	idStr := r.PathValue("id")
	action := r.PathValue("action")
	id, err := strconv.Atoi(idStr)
	if err != nil || id <= 0 {
		writeJSONError(w, http.StatusBadRequest, "invalid id")
		return
	}
	switch action {
	case "approve", "reject", "retire":
	default:
		writeJSONError(w, http.StatusBadRequest, "unknown action")
		return
	}
	_, serr := s.socketCallForRequest(r, map[string]any{
		"method": "collab_rules." + action,
		"id":     id,
	})
	if serr != nil {
		writeJSONError(w, http.StatusInternalServerError, serr.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]string{"status": "ok"})
}

type pluginInfo struct {
	Name    string `json:"name"`
	Version string `json:"version,omitempty"`
	Kind    string `json:"kind,omitempty"`
	Enabled bool   `json:"enabled"`
	Source  string `json:"source_path,omitempty"`
}

func (s *server) handlePluginsList(w http.ResponseWriter, r *http.Request) {
	resp, err := s.socketCallForRequest(r, map[string]any{"method": "plugin.list"})
	w.Header().Set("Content-Type", "application/json")
	if err != nil || resp == nil {
		writeJSONError(w, http.StatusNotFound, "plugin loader is not available")
		return
	}
	if data, ok := resp["data"]; ok {
		w.Write(data)
	} else {
		fmt.Fprintf(w, "[]")
	}
}

func (s *server) handlePluginToggle(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		writeJSONError(w, http.StatusMethodNotAllowed, "method not allowed")
		return
	}
	name := r.PathValue("name")
	if name == "" {
		writeJSONError(w, http.StatusBadRequest, "plugin name required")
		return
	}

	var reqBody struct {
		Enabled *bool `json:"enabled"`
	}
	_ = decodeBoundedJSON(r, &reqBody)

	var targetEnabled bool
	if reqBody.Enabled != nil {
		targetEnabled = *reqBody.Enabled
	} else {
		resp, err := s.socketCallForRequest(r, map[string]any{"method": "plugin.list"})
		if err != nil || resp == nil {
			writeJSONError(w, http.StatusServiceUnavailable, "failed to load plugins")
			return
		}
		var plugins []pluginInfo
		if data, ok := resp["data"]; ok {
			_ = json.Unmarshal(data, &plugins)
		}
		found := false
		enabled := false
		for _, plugin := range plugins {
			if plugin.Name == name {
				found = true
				enabled = plugin.Enabled
				break
			}
		}
		if !found {
			writeJSONError(w, http.StatusNotFound, "plugin not found")
			return
		}
		targetEnabled = !enabled
	}

	method := "plugin.enable"
	if !targetEnabled {
		method = "plugin.disable"
	}
	resp, err := s.socketCallForRequest(r, map[string]any{"method": method, "name": name})
	if err != nil || resp == nil {
		writeJSONError(w, http.StatusInternalServerError, "failed to toggle plugin")
		return
	}
	w.Header().Set("Content-Type", "application/json")
	if data, ok := resp["data"]; ok {
		w.Write(data)
	} else {
		_ = json.NewEncoder(w).Encode(map[string]any{"name": name, "enabled": targetEnabled})
	}
}

func (s *server) handleWorkflowByChannel(w http.ResponseWriter, r *http.Request) {
	channel := r.PathValue("channel")
	if channel == "" {
		writeJSONError(w, http.StatusBadRequest, "channel required")
		return
	}

	raw, err := s.mcpStructured(r, "session_list", map[string]any{"limit": 100})
	if err != nil {
		writeJSONError(w, http.StatusServiceUnavailable, err.Error())
		return
	}

	var payload struct {
		Sessions []workflowSessionInfo `json:"sessions"`
	}
	if err := json.Unmarshal(raw, &payload); err != nil {
		writeJSONError(w, http.StatusInternalServerError, "invalid workflow response")
		return
	}

	var selected *workflowSessionInfo
	for i := range payload.Sessions {
		session := &payload.Sessions[i]
		if session.Channel != channel {
			continue
		}
		if session.Status != "active" && session.Status != "paused" {
			continue
		}
		if selected == nil ||
			(session.Status == "active" && selected.Status != "active") ||
			(session.Status == selected.Status && session.UpdatedAt > selected.UpdatedAt) {
			selected = session
		}
	}

	if selected == nil {
		writeJSONError(w, http.StatusNotFound, fmt.Sprintf("workflow session for channel %q not found", channel))
		return
	}

	w.Header().Set("Content-Type", "application/json")
	_ = json.NewEncoder(w).Encode(selected)
}

func (s *server) handleWorkflowPause(w http.ResponseWriter, r *http.Request) {
	id, err := strconv.Atoi(r.PathValue("id"))
	if err != nil || id <= 0 {
		writeJSONError(w, http.StatusBadRequest, "invalid workflow id")
		return
	}
	var body struct {
		Reason string `json:"reason"`
	}
	_ = decodeBoundedJSON(r, &body)
	if body.Reason == "" {
		body.Reason = "manual"
	}

	raw, err := s.mcpStructured(r, "session_pause", map[string]any{
		"id":     id,
		"reason": body.Reason,
	})
	if err != nil {
		writeJSONError(w, http.StatusServiceUnavailable, err.Error())
		return
	}

	w.Header().Set("Content-Type", "application/json")
	w.Write(raw)
}
