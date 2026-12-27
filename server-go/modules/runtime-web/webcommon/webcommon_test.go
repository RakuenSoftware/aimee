package webcommon

import (
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/x509"
	"encoding/pem"
	"net"
	"net/http"
	"net/http/httptest"
	"testing"
	"time"
)

func TestBaselineHeadersAndHelpers(t *testing.T) {
	rec := httptest.NewRecorder()
	ApplyBaselineSecurityHeaders(rec.Header())
	if got := rec.Header().Get("X-Content-Type-Options"); got != "nosniff" {
		t.Fatalf("X-Content-Type-Options = %q", got)
	}
	if got := rec.Header().Get("X-Frame-Options"); got != "SAMEORIGIN" {
		t.Fatalf("X-Frame-Options = %q", got)
	}
	WriteJSON(rec, http.StatusCreated, map[string]bool{"ok": true})
	if rec.Code != http.StatusCreated {
		t.Fatalf("status = %d", rec.Code)
	}
	if !ConstEq("secret", "secret") || ConstEq("secret", "other") {
		t.Fatal("ConstEq mismatch")
	}
	req := httptest.NewRequest(http.MethodGet, "/", nil)
	req.RemoteAddr = "127.0.0.1:43210"
	if got := ClientIP(req); got != "127.0.0.1" {
		t.Fatalf("ClientIP = %q", got)
	}
}

func TestFailureLimiter(t *testing.T) {
	rl := NewFailureLimiter(2, time.Minute)
	if !rl.Allow("1.2.3.4") {
		t.Fatal("expected initial Allow")
	}
	rl.Fail("1.2.3.4")
	if !rl.Allow("1.2.3.4") {
		t.Fatal("expected Allow after 1/2 failures")
	}
	rl.Fail("1.2.3.4")
	if rl.Allow("1.2.3.4") {
		t.Fatal("expected block after 2/2 failures")
	}
	rl.Reset("1.2.3.4")
	if !rl.Allow("1.2.3.4") {
		t.Fatal("expected Allow after Reset")
	}
}

func TestGenerateSelfSignedCertPEM(t *testing.T) {
	priv, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		t.Fatalf("GenerateKey: %v", err)
	}
	now := time.Now()
	pemBytes, err := GenerateSelfSignedCertPEM(priv, SelfSignedCertOptions{
		CommonName:  "aimee-test",
		DNSNames:    []string{"localhost"},
		IPAddresses: []net.IP{net.ParseIP("127.0.0.1")},
		NotBefore:   now.Add(-time.Minute),
		NotAfter:    now.Add(time.Hour),
		IsCA:        true,
	})
	if err != nil {
		t.Fatalf("GenerateSelfSignedCertPEM: %v", err)
	}
	block, _ := pem.Decode(pemBytes)
	if block == nil || block.Type != "CERTIFICATE" {
		t.Fatalf("invalid PEM block: %v", block)
	}
	cert, err := x509.ParseCertificate(block.Bytes)
	if err != nil {
		t.Fatalf("ParseCertificate: %v", err)
	}
	if cert.Subject.CommonName != "aimee-test" {
		t.Fatalf("CommonName = %q", cert.Subject.CommonName)
	}
	if !cert.IsCA || len(cert.DNSNames) != 1 || cert.DNSNames[0] != "localhost" {
		t.Fatalf("unexpected cert fields: IsCA=%v DNSNames=%v", cert.IsCA, cert.DNSNames)
	}
}
