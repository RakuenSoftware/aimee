package main

import (
	"context"
	"encoding/json"
	"errors"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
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

	// Service account "aimee" must be rejected by trusted proxy auth.
	svcReq := httptest.NewRequest(http.MethodGet, "/v1/models", nil)
	svcReq.RemoteAddr = "127.0.0.1:42311"
	svcReq.Header.Set(trustedProxySecretHeader, secret)
	svcReq.Header.Set(defaultTrustedProxyUserHeader, "aimee")
	if got := s.sessionUsername(svcReq); got != "" {
		t.Fatalf("reserved account 'aimee' must be rejected, got %q", got)
	}
}

func TestNoTLSRequiresLoopbackBind(t *testing.T) {
	for _, okAddr := range []string{"127.0.0.1:8444", "localhost:8444", "[::1]:8444"} {
		if !isLoopbackListenAddr(okAddr) {
			t.Errorf("isLoopbackListenAddr(%q) = false, want true", okAddr)
		}
	}
	for _, badAddr := range []string{":8444", "0.0.0.0:8444", "[::]:8444", "192.168.1.100:8444", ""} {
		if isLoopbackListenAddr(badAddr) {
			t.Errorf("isLoopbackListenAddr(%q) = true, want false", badAddr)
		}
	}
}

func TestEmbeddedUpstreamV1TransportSelection(t *testing.T) {
	profDir := t.TempDir()
	tlsDir := filepath.Join(profDir, "tls")
	if err := os.MkdirAll(tlsDir, 0o700); err != nil {
		t.Fatal(err)
	}
	for _, f := range []string{
		filepath.Join(tlsDir, "client.crt"),
		filepath.Join(tlsDir, "client.key"),
		filepath.Join(profDir, "remote-ca.pem"),
	} {
		if err := os.WriteFile(f, []byte("dummy"), 0o600); err != nil {
			t.Fatal(err)
		}
	}
	if err := os.WriteFile(filepath.Join(profDir, "remote.conf"), []byte("https://192.168.1.100:8743\ntok-abc\n"), 0o600); err != nil {
		t.Fatal(err)
	}

	s := &server{
		cfg: &config{
			profile:            deploymentProfileEmbedded,
			upstreamURL:        "https://192.168.1.100:8743",
			upstreamProfileDir: profDir,
			socketPath:         filepath.Join(t.TempDir(), "aimee-server.sock"),
		},
	}
	if !s.usesUpstreamV1() {
		t.Fatal("expected usesUpstreamV1() == true when embedded profile has enrolled upstream")
	}
	tr, base, up := s.v1EndpointTransport()
	if !up || base != "https://192.168.1.100:8743" || tr.TLSHome != profDir || tr.Bearer != "tok-abc" {
		t.Fatalf("unexpected upstream transport: up=%v base=%q tr=%+v", up, base, tr)
	}
	if tr2, _, _ := s.v1EndpointTransport(); tr2 != tr {
		t.Fatal("expected v1EndpointTransport to reuse cached transport for identical upstream config")
	}

	// Rotating the enrolled client certificate in-place must invalidate the
	// cached transport once the profile stat cache refreshes (no restart needed).
	if err := os.WriteFile(filepath.Join(profDir, "tls", "client.crt"), []byte("rotated-cert-pem-payload"), 0o600); err != nil {
		t.Fatal(err)
	}
	upstreamProfileCacheMu.Lock()
	delete(upstreamProfileCache, profDir)
	upstreamProfileCacheMu.Unlock()
	if trRotated, _, upRotated := s.v1EndpointTransport(); !upRotated || trRotated == tr {
		t.Fatal("expected v1EndpointTransport to build a fresh transport after mTLS client cert rotation")
	}

	// Upstream-only embedded server without socketPath should still authorize OpenAI requests.
	s.cfg.socketPath = ""
	s.trustedProxy = &trustedProxyAuth{
		secret:       []byte(strings.Repeat("k", 40)),
		userHeader:   defaultTrustedProxyUserHeader,
		secretHeader: trustedProxySecretHeader,
	}
	upReq := httptest.NewRequest(http.MethodGet, "/v1/models", nil)
	upReq.RemoteAddr = "127.0.0.1:42312"
	upReq.Header.Set(trustedProxySecretHeader, strings.Repeat("k", 40))
	upReq.Header.Set(defaultTrustedProxyUserHeader, "admin")
	if !s.openAIBearerOK(upReq) {
		t.Fatal("expected openAIBearerOK == true for embedded upstream-proxied request without local socketPath")
	}
	s.cfg.socketPath = filepath.Join(t.TempDir(), "aimee-server.sock")

	// With an explicit upstreamProfileDir whose enrolled files are missing,
	// fail closed (503) instead of silently falling back to local UDS state.
	s.cfg.upstreamProfileDir = filepath.Join(t.TempDir(), "missing-profile")
	if s.usesUpstreamV1() {
		t.Fatal("expected usesUpstreamV1() == false for missing upstreamProfileDir")
	}
	st, _, err := s.v1Request(context.Background(), http.MethodGet, "/v1/health", nil)
	if !errors.Is(err, errUpstreamProfileUnavailable) || st != http.StatusServiceUnavailable {
		t.Fatalf("expected fail-closed 503 for missing upstream profile, got status=%d err=%v", st, err)
	}

	// Without enrolled profile dir, must fall back to local UDS.
	s.cfg.upstreamProfileDir = ""
	if s.usesUpstreamV1() {
		t.Fatal("expected usesUpstreamV1() == false without upstreamProfileDir")
	}
	trLocal, baseLocal, upLocal := s.v1EndpointTransport()
	if upLocal || baseLocal != "http://aimee" || !strings.HasPrefix(trLocal.Endpoint, "unix:") {
		t.Fatalf("unexpected local transport: up=%v base=%q tr=%+v", upLocal, baseLocal, trLocal)
	}
}

func TestHandleSPAETagNotModified(t *testing.T) {
	body, etag := buildSPAWithETag([]byte("<html><head></head><body>ok</body></html>"), "/aimee-app")
	s := &server{
		spaBody: body,
		spaETag: etag,
		spaCSP:  contentSecurityPolicy(body),
	}
	first := httptest.NewRecorder()
	s.handleSPA(first, httptest.NewRequest(http.MethodGet, "/dashboard", nil))
	if first.Code != http.StatusOK {
		t.Fatalf("first SPA status=%d, want 200", first.Code)
	}
	if got := first.Header().Get("ETag"); got != etag {
		t.Fatalf("ETag=%q, want %q", got, etag)
	}
	second := httptest.NewRecorder()
	req := httptest.NewRequest(http.MethodGet, "/dashboard", nil)
	req.Header.Set("If-None-Match", etag)
	s.handleSPA(second, req)
	if second.Code != http.StatusNotModified {
		t.Fatalf("conditional SPA status=%d, want 304", second.Code)
	}
}
