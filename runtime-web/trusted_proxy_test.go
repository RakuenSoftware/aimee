package main

import (
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"sync/atomic"
	"testing"
)

var testTrustedProxySecret = strings.Repeat("a", 64)

func writeTestSecretFile(t *testing.T, content string, mode os.FileMode) string {
	t.Helper()
	p := filepath.Join(t.TempDir(), "proxy.secret")
	if err := os.WriteFile(p, []byte(content), 0o600); err != nil {
		t.Fatalf("write secret file: %v", err)
	}
	if err := os.Chmod(p, mode); err != nil {
		t.Fatalf("chmod secret file: %v", err)
	}
	return p
}

func TestLoadTrustedProxyAuthValidation(t *testing.T) {
	if tp, err := loadTrustedProxyAuth(&config{}); err != nil || tp != nil {
		t.Fatalf("empty config: got (%v, %v), want (nil, nil)", tp, err)
	}

	if _, err := loadTrustedProxyAuth(&config{trustedProxySecretFile: filepath.Join(t.TempDir(), "missing")}); err == nil {
		t.Fatal("expected error for missing secret file")
	}

	worldReadable := writeTestSecretFile(t, testTrustedProxySecret+"\n", 0o644)
	if _, err := loadTrustedProxyAuth(&config{trustedProxySecretFile: worldReadable}); err == nil {
		t.Fatal("expected error for world-readable secret file")
	}

	tooShort := writeTestSecretFile(t, "short-secret\n", 0o600)
	if _, err := loadTrustedProxyAuth(&config{trustedProxySecretFile: tooShort}); err == nil {
		t.Fatal("expected error for short secret file")
	}

	realFile := writeTestSecretFile(t, testTrustedProxySecret+"\n", 0o600)
	linkPath := filepath.Join(t.TempDir(), "link.secret")
	if err := os.Symlink(realFile, linkPath); err != nil {
		t.Fatalf("symlink: %v", err)
	}
	if _, err := loadTrustedProxyAuth(&config{trustedProxySecretFile: linkPath}); err == nil {
		t.Fatal("expected error for symlink secret file")
	}

	groupReadable := writeTestSecretFile(t, testTrustedProxySecret+"\n", 0o640)
	tp, err := loadTrustedProxyAuth(&config{trustedProxySecretFile: groupReadable})
	if err != nil || tp == nil {
		t.Fatalf("valid 0640 secret file failed: tp=%v err=%v", tp, err)
	}
	if tp.userHeader != defaultTrustedProxyUserHeader {
		t.Fatalf("default user header = %q, want %q", tp.userHeader, defaultTrustedProxyUserHeader)
	}
}

func TestTrustedProxyAuthSecurityBoundaries(t *testing.T) {
	var activations atomic.Int32
	secretFile := writeTestSecretFile(t, testTrustedProxySecret+"\n", 0o600)
	tp, err := loadTrustedProxyAuth(&config{
		trustedProxySecretFile: secretFile,
		trustedProxyUserHeader: "X-Aimee-Forwarded-User",
	})
	if err != nil {
		t.Fatalf("loadTrustedProxyAuth: %v", err)
	}
	tp.activateMemory = func(username string) error {
		activations.Add(1)
		return nil
	}

	s := &server{
		cfg: &config{
			profile:  deploymentProfileEmbedded,
			basePath: "/aimee-app",
		},
		authMode:     newAuthModeResolver(),
		trustedProxy: tp,
		accounts:     disabledIdentityStore{},
		identity:     disabledIdentityStore{},
	}

	// Non-loopback must always be rejected even with exact secret + valid user.
	nonLoopback := httptest.NewRequest(http.MethodGet, "/api/auth/me", nil)
	nonLoopback.RemoteAddr = "192.168.1.50:44444"
	nonLoopback.Header.Set(trustedProxySecretHeader, testTrustedProxySecret)
	nonLoopback.Header.Set("X-Aimee-Forwarded-User", "admin")
	rr := httptest.NewRecorder()
	s.requireAuth(s.handleMe)(rr, nonLoopback)
	if rr.Code != http.StatusUnauthorized {
		t.Fatalf("non-loopback status = %d, want 401", rr.Code)
	}

	// Missing or wrong secret from loopback must be rejected.
	for _, secret := range []string{"", "wrong-secret"} {
		req := httptest.NewRequest(http.MethodGet, "/api/auth/me", nil)
		req.RemoteAddr = "127.0.0.1:51234"
		if secret != "" {
			req.Header.Set(trustedProxySecretHeader, secret)
		}
		req.Header.Set("X-Aimee-Forwarded-User", "admin")
		rec := httptest.NewRecorder()
		s.requireAuth(s.handleMe)(rec, req)
		if rec.Code != http.StatusUnauthorized {
			t.Fatalf("secret %q status = %d, want 401", secret, rec.Code)
		}
	}

	// Reserved or malformed usernames must be rejected.
	for _, badUser := range []string{"", "root", "nobody", "www-data", "Admin", "../alice", "native-maintenance:alice", "alice;id"} {
		req := httptest.NewRequest(http.MethodGet, "/api/auth/me", nil)
		req.RemoteAddr = "127.0.0.1:51234"
		req.Header.Set(trustedProxySecretHeader, testTrustedProxySecret)
		req.Header.Set("X-Aimee-Forwarded-User", badUser)
		rec := httptest.NewRecorder()
		s.requireAuth(s.handleMe)(rec, req)
		if rec.Code != http.StatusUnauthorized {
			t.Fatalf("badUser %q status = %d, want 401", badUser, rec.Code)
		}
	}

	// Valid loopback IPv4 + IPv6 requests succeed and activate memory once per user.
	for _, remote := range []string{"127.0.0.1:51234", "[::1]:51235"} {
		req := httptest.NewRequest(http.MethodGet, "/api/auth/me", nil)
		req.RemoteAddr = remote
		req.Header.Set(trustedProxySecretHeader, testTrustedProxySecret)
		req.Header.Set("X-Aimee-Forwarded-User", "alice")
		rec := httptest.NewRecorder()
		s.requireAuth(s.handleMe)(rec, req)
		if rec.Code != http.StatusOK {
			t.Fatalf("remote %s status = %d, want 200", remote, rec.Code)
		}
		var body map[string]string
		if err := json.Unmarshal(rec.Body.Bytes(), &body); err != nil {
			t.Fatalf("decode me: %v", err)
		}
		if body["username"] != "alice" {
			t.Fatalf("unexpected /api/auth/me payload: %#v", body)
		}
	}
	if got := activations.Load(); got != 1 {
		t.Fatalf("memory activations for alice = %d, want 1 (cached)", got)
	}

	// GET /api/deployment/profile advertises auth_mode=trusted_proxy and trusted_proxy=true.
	profRec := httptest.NewRecorder()
	s.handleDeploymentProfile(profRec, withUser(httptest.NewRequest(http.MethodGet, "/api/deployment/profile", nil), "alice"))
	if !strings.Contains(profRec.Body.String(), `"auth_mode":"trusted_proxy"`) || !strings.Contains(profRec.Body.String(), `"trusted_proxy":true`) {
		t.Fatalf("/api/deployment/profile body = %s", profRec.Body.String())
	}

	// Local password login is refused in trusted proxy mode.
	loginReq := httptest.NewRequest(http.MethodPost, "/api/auth/login", strings.NewReader(`{"username":"alice","password":"secret"}`))
	loginRec := httptest.NewRecorder()
	s.handleAuthLogin(loginRec, loginReq)
	if loginRec.Code != http.StatusForbidden {
		t.Fatalf("POST /api/auth/login status = %d, want 403", loginRec.Code)
	}

	// GET /api/auth/mode reports trusted_proxy; GET /api/setup/account is complete; POST is 409.
	modeRec := httptest.NewRecorder()
	s.handleAuthMode(modeRec, httptest.NewRequest(http.MethodGet, "/api/auth/mode", nil))
	if !strings.Contains(modeRec.Body.String(), `"trusted_proxy"`) {
		t.Fatalf("/api/auth/mode body = %s, want trusted_proxy", modeRec.Body.String())
	}

	setupGet := httptest.NewRecorder()
	s.handleSetupAccount(setupGet, withUser(httptest.NewRequest(http.MethodGet, "/api/setup/account", nil), "alice"))
	if !strings.Contains(setupGet.Body.String(), `"complete":true`) || !strings.Contains(setupGet.Body.String(), `"trusted_proxy"`) {
		t.Fatalf("GET /api/setup/account = %s", setupGet.Body.String())
	}

	setupPost := httptest.NewRecorder()
	s.handleSetupAccount(setupPost, withUser(httptest.NewRequest(http.MethodPost, "/api/setup/account", strings.NewReader(`{}`)), "alice"))
	if setupPost.Code != http.StatusConflict {
		t.Fatalf("POST /api/setup/account status = %d, want 409", setupPost.Code)
	}

	// GET /login redirects when proxy-authenticated and renders form-free page for health probe otherwise.
	authLoginPage := httptest.NewRequest(http.MethodGet, "/login", nil)
	authLoginPage.RemoteAddr = "127.0.0.1:51234"
	authLoginPage.Header.Set(trustedProxySecretHeader, testTrustedProxySecret)
	authLoginPage.Header.Set("X-Aimee-Forwarded-User", "alice")
	authLoginRec := httptest.NewRecorder()
	s.handleLogin(authLoginRec, authLoginPage)
	if authLoginRec.Code != http.StatusFound || authLoginRec.Header().Get("Location") != "/aimee-app/dashboard" {
		t.Fatalf("authenticated GET /login = %d -> %q", authLoginRec.Code, authLoginRec.Header().Get("Location"))
	}

	probeLoginRec := httptest.NewRecorder()
	s.handleLogin(probeLoginRec, httptest.NewRequest(http.MethodGet, "/login", nil))
	if probeLoginRec.Code != http.StatusOK || strings.Contains(probeLoginRec.Body.String(), "<form") {
		t.Fatalf("unauthenticated GET /login = %d, body=%s", probeLoginRec.Code, probeLoginRec.Body.String())
	}
}
