package main

import (
	"context"
	"fmt"
	"net/http"
)

// handleRoles proxies GET /v1/role_templates — the list of delegate role names
// (the shared vocabulary personas and agents are matched on). Degrades to an
// empty list so the Personas page renders when aimee-server is unreachable.
func (s *server) handleRoles(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodGet {
		writeJSONError(w, http.StatusMethodNotAllowed, "method not allowed")
		return
	}
	ctx, cancel := context.WithTimeout(r.Context(), socketCallTimeout)
	defer cancel()
	st, data, err := s.v1Request(ctx, http.MethodGet, "/v1/role_templates", nil)
	w.Header().Set("Content-Type", "application/json")
	if err != nil || st != http.StatusOK {
		fmt.Fprintf(w, `{"role_templates":[]}`)
		return
	}
	w.Write(data)
}

// handleRoleItem proxies per-role show/upsert/delete so the Personas page can
// edit a role and what it does (its template body). Forwards to aimee-server's
// admin-gated /v1/role_templates/<name> routes over the trusted UDS, verbatim:
//
//	GET    /api/roles/<name>  -> {"content": "<markdown body>"}
//	PUT    /api/roles/<name>  -> create or edit (body {"content": "..."})
//	DELETE /api/roles/<name>  -> remove (built-ins reset to the bundled default)
func (s *server) handleRoleItem(w http.ResponseWriter, r *http.Request) {
	seg, ok := safeSingleSegment(r.URL.Path, "/api/roles/")
	if !ok {
		writeJSONError(w, http.StatusBadRequest, "bad role name")
		return
	}
	v1path := "/v1/role_templates/" + seg

	var method string
	var body []byte
	switch r.Method {
	case http.MethodGet:
		method = http.MethodGet
	case http.MethodPut:
		method = http.MethodPut
		var ok bool
		body, ok = readBoundedBody(w, r, maxControlJSONBodyBytes)
		if !ok {
			return
		}
	case http.MethodDelete:
		method = http.MethodDelete
	default:
		writeJSONError(w, http.StatusMethodNotAllowed, "method not allowed")
		return
	}

	ctx, cancel := context.WithTimeout(r.Context(), socketCallTimeout)
	defer cancel()
	st, data, err := s.v1Request(ctx, method, v1path, body)
	w.Header().Set("Content-Type", "application/json")
	if err != nil {
		writeJSONError(w, http.StatusBadGateway, "role service unreachable")
		return
	}
	w.WriteHeader(st)
	w.Write(data)
}
