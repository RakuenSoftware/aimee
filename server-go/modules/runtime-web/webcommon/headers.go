// Package webcommon provides shared HTTP response security helpers used by
// both runtime-web and control-web.
package webcommon

import (
	"crypto/sha256"
	"crypto/subtle"
	"encoding/base64"
	"encoding/json"
	"errors"
	"io"
	"net"
	"net/http"
	"regexp"
)

var (
	// InlineScriptRE matches inline <script> blocks in single-file SPAs.
	InlineScriptRE = regexp.MustCompile(`(?s)<script[^>]*>(.*?)</script>`)
	// InlineStyleRE matches inline <style> blocks in single-file SPAs.
	InlineStyleRE = regexp.MustCompile(`(?s)<style[^>]*>(.*?)</style>`)
)

// InlineHashes computes CSP 'sha256-...' tokens for every submatch captured by re.
func InlineHashes(html []byte, re *regexp.Regexp) []string {
	matches := re.FindAllSubmatch(html, -1)
	if len(matches) == 0 {
		return nil
	}
	hashes := make([]string, 0, len(matches))
	for _, m := range matches {
		sum := sha256.Sum256(m[1])
		hashes = append(hashes, "'sha256-"+base64.StdEncoding.EncodeToString(sum[:])+"'")
	}
	return hashes
}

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

// WriteJSONError writes a standard JSON error envelope {"error": msg}.
func WriteJSONError(w http.ResponseWriter, status int, msg string) {
	WriteJSON(w, status, map[string]string{"error": msg})
}

// DecodeJSONBounded decodes a JSON request body bounded to limit bytes.
func DecodeJSONBounded(r *http.Request, limit int64, dst any) error {
	return json.NewDecoder(io.LimitReader(r.Body, limit)).Decode(dst)
}

// DecodeJSONStrictBounded decodes a single JSON value bounded to limit bytes,
// rejecting unknown fields and any trailing JSON values.
func DecodeJSONStrictBounded(r *http.Request, limit int64, dst any) error {
	dec := json.NewDecoder(io.LimitReader(r.Body, limit))
	dec.DisallowUnknownFields()
	if err := dec.Decode(dst); err != nil {
		return err
	}
	if err := dec.Decode(&struct{}{}); err != io.EOF {
		return errors.New("request body must contain a single JSON value")
	}
	return nil
}

// ZeroBytes overwrites every byte in b with zero to scrub sensitive material.
func ZeroBytes(b []byte) {
	for i := range b {
		b[i] = 0
	}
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
