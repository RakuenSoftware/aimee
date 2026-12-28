package main

import (
	"encoding/json"
	"fmt"
	"net/http"
	"strings"
)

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

func isAPIPath(path string) bool {
	return strings.HasPrefix(path, "/api/") || path == "/api" ||
		strings.HasPrefix(path, "/v1/") || path == "/v1"
}

// handleMe returns the authenticated identity used to scope chat persistence
// and browser-cache ownership. requireAuth injects this trusted value.
func (s *server) handleMe(w http.ResponseWriter, r *http.Request) {
	w.Header().Set("Content-Type", "application/json")
	json.NewEncoder(w).Encode(map[string]string{"username": currentUser(r)})
}
