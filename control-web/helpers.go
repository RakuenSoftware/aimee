package main

import (
	"net/http"
	"net/url"

	"github.com/RakuenSoftware/aimee/server-go/modules/runtime-web/webcommon"
)

func writeJSON(w http.ResponseWriter, status int, v any) {
	webcommon.WriteJSON(w, status, v)
}

func writeJSONError(w http.ResponseWriter, status int, msg string) {
	webcommon.WriteJSONError(w, status, msg)
}

// constEq is a constant-time string compare (for secrets like the break-glass
// bearer and the CSRF token).
func constEq(a, b string) bool {
	return webcommon.ConstEq(a, b)
}

func clientIP(r *http.Request) string {
	return webcommon.ClientIP(r)
}

// oidcOrigin returns the scheme://host[:port] of an issuer URL, for the CSP
// allowlist. Empty string if the issuer is not a parseable absolute URL.
func oidcOrigin(issuer string) string {
	if issuer == "" {
		return ""
	}
	u, err := url.Parse(issuer)
	if err != nil || u.Scheme == "" || u.Host == "" {
		return ""
	}
	return u.Scheme + "://" + u.Host
}
