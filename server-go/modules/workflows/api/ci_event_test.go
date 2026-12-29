package api

import (
	"bytes"
	"crypto/hmac"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"testing"
)

func signCIEvent(secret, prRef, headSHA, status string) string {
	mac := hmac.New(sha256.New, []byte(secret))
	_, _ = mac.Write([]byte(prRef + "|" + headSHA + "|" + status))
	return hex.EncodeToString(mac.Sum(nil))
}

func TestDevCIEventAuthAndValidation(t *testing.T) {
	srv, err := New(nil, nil)
	if err != nil {
		t.Fatal(err)
	}

	// Missing secret fails closed with 503.
	req := httptest.NewRequest(http.MethodPost, "/v1/dev/ci-event", bytes.NewBufferString(`{}`))
	rec := httptest.NewRecorder()
	srv.ServeHTTP(rec, req)
	if rec.Code != http.StatusServiceUnavailable {
		t.Fatalf("missing secret status = %d, want 503", rec.Code)
	}

	srv.SetCIWebhookSecret("test-secret")

	// Bad signature returns 401.
	body, _ := json.Marshal(map[string]string{
		"pr_ref":    "https://github.com/org/repo/pull/10",
		"head_sha":  "abc123",
		"status":    "passed",
		"signature": "0000",
	})
	req = httptest.NewRequest(http.MethodPost, "/v1/dev/ci-event", bytes.NewReader(body))
	rec = httptest.NewRecorder()
	srv.ServeHTTP(rec, req)
	if rec.Code != http.StatusUnauthorized {
		t.Fatalf("bad sig status = %d, want 401", rec.Code)
	}

	// Invalid status returns 400.
	body, _ = json.Marshal(map[string]string{
		"pr_ref":    "https://github.com/org/repo/pull/10",
		"head_sha":  "abc123",
		"status":    "bogus",
		"signature": signCIEvent("test-secret", "https://github.com/org/repo/pull/10", "abc123", "bogus"),
	})
	req = httptest.NewRequest(http.MethodPost, "/v1/dev/ci-event", bytes.NewReader(body))
	rec = httptest.NewRecorder()
	srv.ServeHTTP(rec, req)
	if rec.Code != http.StatusBadRequest {
		t.Fatalf("invalid status code = %d, want 400", rec.Code)
	}

	// Valid HMAC passes signature check helper.
	sig := signCIEvent("test-secret", "https://github.com/org/repo/pull/10", "abc123", "passed")
	if !verifyCIWebhookSignature("test-secret", "https://github.com/org/repo/pull/10", "abc123", "passed", sig) {
		t.Fatal("valid HMAC rejected")
	}
}
