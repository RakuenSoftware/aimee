package main

import (
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
)

func TestSecurityHeaders(t *testing.T) {
	s := &server{}
	h := s.securityHeaders(http.HandlerFunc(func(w http.ResponseWriter, _ *http.Request) {
		w.WriteHeader(http.StatusNoContent)
	}))
	r := httptest.NewRecorder()
	h.ServeHTTP(r, httptest.NewRequest(http.MethodGet, "/login", nil))

	want := map[string]string{
		"X-Content-Type-Options": "nosniff",
		"X-Frame-Options":        "SAMEORIGIN",
		"Referrer-Policy":        "no-referrer",
		"Permissions-Policy":     "geolocation=(), microphone=(), camera=(), usb=()",
	}
	for name, value := range want {
		if got := r.Header().Get(name); got != value {
			t.Errorf("%s=%q, want %q", name, got, value)
		}
	}
}

func TestContentSecurityPolicyPinsInlineScripts(t *testing.T) {
	csp := contentSecurityPolicy([]byte(`<html><script>safe()</script><style>x{color:red}</style></html>`))
	for _, want := range []string{
		"default-src 'self'",
		"script-src 'self' 'sha256-",
		"script-src-attr 'none'",
		"style-src 'self' 'unsafe-inline'",
		"frame-src 'self'",
		"frame-ancestors 'self'",
		"object-src 'none'",
	} {
		if !strings.Contains(csp, want) {
			t.Errorf("CSP %q does not contain %q", csp, want)
		}
	}
	if strings.Contains(csp, "script-src 'self' 'unsafe-inline'") {
		t.Fatalf("inline scripts must be hash-pinned: %s", csp)
	}
}

func TestPageHandlersSetContentSecurityPolicy(t *testing.T) {
	s := &server{
		loginCSP: contentSecurityPolicy([]byte(loginHTML)),
		spaCSP:   contentSecurityPolicy(spaHTML),
	}

	login := httptest.NewRecorder()
	s.handleLogin(login, httptest.NewRequest(http.MethodGet, "/login", nil))
	if got := login.Header().Get("Content-Security-Policy"); got == "" {
		t.Fatal("login response is missing Content-Security-Policy")
	}

	spa := httptest.NewRecorder()
	s.handleSPA(spa, httptest.NewRequest(http.MethodGet, "/chat", nil))
	if got := spa.Header().Get("Content-Security-Policy"); got == "" {
		t.Fatal("SPA response is missing Content-Security-Policy")
	}
}

func TestEmbeddedProfileDisablesFullFatRoutesAndSetsLandingPath(t *testing.T) {
	cfg := &config{
		port:        8443,
		bindAddr:    "127.0.0.1:8443",
		noTLS:       true,
		profile:     normalizeDeploymentProfile("embedded"),
		basePath:    normalizeBasePath("/aimee-app/"),
		upstreamURL: "https://aimee.lan:8743",
	}
	if !cfg.isEmbedded() {
		t.Fatal("expected cfg.isEmbedded() == true")
	}
	if cfg.tlsEnabled() {
		t.Fatal("expected tlsEnabled() == false when noTLS=true")
	}
	if got := cfg.landingPath(); got != "/aimee-app/dashboard" {
		t.Fatalf("landingPath=%q, want /aimee-app/dashboard", got)
	}

	s := &server{cfg: cfg}
	mux := http.NewServeMux()
	s.registerRoutes(mux)

	for _, blocked := range []string{
		"/chat",
		"/editor",
		"/vscode",
		"/edit-workflows",
		"/workflow-actions",
		"/roundtable",
		"/projects",
		"/graph",
		"/api/chat/send",
		"/api/chat/cancel",
		"/api/chat/control-reply",
		"/api/workflow/defs",
		"/api/roundtables",
		"/api/graph/hubs",
		"/api/git/projects",
		"/api/deploy/apply",
	} {
		rec := httptest.NewRecorder()
		mux.ServeHTTP(rec, httptest.NewRequest(http.MethodGet, blocked, nil))
		if rec.Code != http.StatusForbidden {
			t.Errorf("embedded %s: status=%d, want 403", blocked, rec.Code)
		}
		var body map[string]any
		if err := json.Unmarshal(rec.Body.Bytes(), &body); err != nil {
			t.Errorf("embedded %s: invalid JSON body: %v", blocked, err)
			continue
		}
		if body["profile"] != "embedded" {
			t.Errorf("embedded %s: profile=%v, want embedded", blocked, body["profile"])
		}
	}

	profRec := httptest.NewRecorder()
	s.handleDeploymentProfile(profRec, httptest.NewRequest(http.MethodGet, "/api/deployment/profile", nil))
	if profRec.Code != http.StatusOK {
		t.Fatalf("profile endpoint status=%d, want 200", profRec.Code)
	}
	var prof map[string]any
	if err := json.Unmarshal(profRec.Body.Bytes(), &prof); err != nil {
		t.Fatalf("profile JSON: %v", err)
	}
	if prof["profile"] != "embedded" || prof["upstream_mode"] != "full_fat" || prof["upstream_url"] != "https://aimee.lan:8743" {
		t.Fatalf("unexpected profile payload: %+v", prof)
	}

	unauthRec := httptest.NewRecorder()
	mux.ServeHTTP(unauthRec, httptest.NewRequest(http.MethodGet, "/dashboard", nil))
	if unauthRec.Code != http.StatusFound {
		t.Fatalf("unauthenticated embedded /dashboard status=%d, want 302", unauthRec.Code)
	}
	if loc := unauthRec.Header().Get("Location"); loc != "/aimee-app/login" {
		t.Fatalf("unauthenticated embedded /dashboard redirect=%q, want /aimee-app/login", loc)
	}

	v1Rec := httptest.NewRecorder()
	mux.ServeHTTP(v1Rec, httptest.NewRequest(http.MethodGet, "/v1/memory/get", nil))
	if v1Rec.Code != http.StatusUnauthorized {
		t.Fatalf("unauthenticated /v1/memory/get status=%d, want 401", v1Rec.Code)
	}
}

func TestSessionUsernameSupportsTrustedProxy(t *testing.T) {
	secret := strings.Repeat("a", 32)
	s := &server{
		trustedProxy: &trustedProxyAuth{
			secret:       []byte(secret),
			userHeader:   defaultTrustedProxyUserHeader,
			secretHeader: trustedProxySecretHeader,
			activated:    map[string]bool{},
		},
	}
	req := httptest.NewRequest(http.MethodGet, "/v1/models", nil)
	req.RemoteAddr = "127.0.0.1:42311"
	req.Header.Set(trustedProxySecretHeader, secret)
	req.Header.Set(defaultTrustedProxyUserHeader, "alice")
	if got := s.sessionUsername(req); got != "alice" {
		t.Fatalf("sessionUsername=%q, want alice", got)
	}

	bad := httptest.NewRequest(http.MethodGet, "/v1/models", nil)
	bad.RemoteAddr = "127.0.0.1:42311"
	if got := s.sessionUsername(bad); got != "" {
		t.Fatalf("unauthenticated trustedProxy sessionUsername=%q, want empty", got)
	}
}
