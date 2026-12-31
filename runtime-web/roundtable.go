package main

import (
	"context"
	"fmt"
	"net/http"
)

// Roundtable preset proxies. The engine owns named roundtable presets as JSON
// files (roundtable_preset.{c,h}); the GUI reaches them over aimee-server's
// admin-gated /v1/roundtables routes on the trusted UDS, mirroring the persona
// proxy (persona.go). Responses are forwarded verbatim.
//
//	GET  /api/roundtables            -> list presets (+ active flag)
//	POST /api/roundtables            -> create a preset (name in body)
//	POST /api/roundtables/active     -> make a preset the active roundtable
//	GET  /api/roundtables/<name>     -> show a preset
//	PUT  /api/roundtables/<name>     -> create or edit a preset
//	DELETE /api/roundtables/<name>   -> remove a preset

// handleRoundtables serves the collection endpoint: GET (list) and POST (create).
func (s *server) handleRoundtables(w http.ResponseWriter, r *http.Request) {
	switch r.Method {
	case http.MethodGet:
		ctx, cancel := context.WithTimeout(r.Context(), socketCallTimeout)
		defer cancel()
		w.Header().Set("Content-Type", "application/json")
		st, data, err := s.v1Request(ctx, http.MethodGet, "/v1/roundtables", nil)
		if err != nil || st != http.StatusOK {
			// Degrade to an empty list so the tab renders rather than erroring.
			fmt.Fprintf(w, `{"roundtables":[],"active":""}`)
			return
		}
		w.Write(data)
	case http.MethodPost:
		if !s.isAdmin(r) {
			writeJSONError(w, http.StatusForbidden, "administrator access required")
			return
		}
		body, ok := readBoundedBody(w, r, maxControlJSONBodyBytes)
		if !ok {
			return
		}
		s.proxyV1JSON(w, r, http.MethodPost, "/v1/roundtables", body, true, "roundtable service unreachable")
	default:
		writeJSONError(w, http.StatusMethodNotAllowed, "method not allowed")
	}
}

// handleRoundtableItem serves the per-name routes plus the /active selector.
func (s *server) handleRoundtableItem(w http.ResponseWriter, r *http.Request) {
	seg, ok := safeSingleSegment(r.URL.Path, "/api/roundtables/")
	if !ok {
		writeJSONError(w, http.StatusBadRequest, "bad preset name")
		return
	}

	// The active-preset selector: POST /api/roundtables/active {name}.
	if seg == "active" {
		if r.Method != http.MethodPost {
			writeJSONError(w, http.StatusMethodNotAllowed, "method not allowed")
			return
		}
		if !s.isAdmin(r) {
			writeJSONError(w, http.StatusForbidden, "administrator access required")
			return
		}
		body, ok := readBoundedBody(w, r, maxControlJSONBodyBytes)
		if !ok {
			return
		}
		s.proxyV1JSON(w, r, http.MethodPost, "/v1/roundtables/active", body, true, "roundtable service unreachable")
		return
	}

	var body []byte
	switch r.Method {
	case http.MethodGet:
	case http.MethodPut:
		if !s.isAdmin(r) {
			writeJSONError(w, http.StatusForbidden, "administrator access required")
			return
		}
		body, ok = readBoundedBody(w, r, maxControlJSONBodyBytes)
		if !ok {
			return
		}
	case http.MethodDelete:
		if !s.isAdmin(r) {
			writeJSONError(w, http.StatusForbidden, "administrator access required")
			return
		}
	default:
		writeJSONError(w, http.StatusMethodNotAllowed, "method not allowed")
		return
	}

	s.proxyV1JSON(w, r, r.Method, "/v1/roundtables/"+seg, body, r.Method != http.MethodGet, "roundtable service unreachable")
}
