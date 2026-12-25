// Package webcommon provides shared HTTP response security helpers used by
// both runtime-web and control-web.
package webcommon

import (
	"crypto/subtle"
	"encoding/json"
	"net"
	"net/http"
)

// ApplyBaselineSecurityHeaders sets response hardening headers safe for both
// runtime-web (including same-origin /vscode iframe/WS) and control-web.
func ApplyBaselineSecurityHeaders(h http.Header) {
	h.Set("X-Content-Type-Options", "nosniff")
	h.Set("X-Frame-Options", "SAMEORIGIN")
	h.Set("Referrer-Policy", "no-referrer")
	h.Set("Permissions-Policy", "geolocation=(), microphone=(), camera=(), usb=()")
}

// WriteJSON encodes v as application/json with the given HTTP status code.
func WriteJSON(w http.ResponseWriter, status int, v any) {
	w.Header().Set("Content-Type", "application/json")
	w.WriteHeader(status)
	_ = json.NewEncoder(w).Encode(v)
}

// ConstEq performs a constant-time string comparison for secrets and CSRF tokens.
func ConstEq(a, b string) bool {
	return subtle.ConstantTimeCompare([]byte(a), []byte(b)) == 1
}

// ClientIP extracts the host IP from r.RemoteAddr without port.
func ClientIP(r *http.Request) string {
	host, _, err := net.SplitHostPort(r.RemoteAddr)
	if err != nil {
		return r.RemoteAddr
	}
	return host
}
