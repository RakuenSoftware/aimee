package main

import (
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/x509"
	"encoding/pem"
	"os"
	"path/filepath"
	"time"

	"github.com/RakuenSoftware/aimee/server-go/modules/runtime-web/webcommon"
)

// ensureTLS returns cert/key paths, generating a self-signed pair in consoleHome
// if none was supplied. Mirrors webchat's auto-TLS: HTTPS by default for
// trusted-LAN use, not a public-internet CA cert.
func ensureTLS(cfg *config) (string, string, error) {
	if cfg.certFile != "" && cfg.keyFile != "" {
		return cfg.certFile, cfg.keyFile, nil
	}
	certPath := filepath.Join(cfg.consoleHome, "console-cert.pem")
	keyPath := filepath.Join(cfg.consoleHome, "console-key.pem")
	if fileExists(certPath) && fileExists(keyPath) {
		return certPath, keyPath, nil
	}

	priv, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		return "", "", err
	}
	now := time.Now()
	certPEM, err := webcommon.GenerateSelfSignedCertPEM(priv, webcommon.SelfSignedCertOptions{
		CommonName: "aimee-control-web",
		DNSNames:   []string{"localhost"},
		NotBefore:  now.Add(-time.Hour),
		NotAfter:   now.AddDate(2, 0, 0),
		KeyUsage:   x509.KeyUsageDigitalSignature | x509.KeyUsageKeyEncipherment,
	})
	if err != nil {
		return "", "", err
	}
	if err := os.WriteFile(certPath, certPEM, 0o600); err != nil {
		return "", "", err
	}
	keyBytes, err := x509.MarshalECPrivateKey(priv)
	if err != nil {
		return "", "", err
	}
	keyOut, err := os.OpenFile(keyPath, os.O_WRONLY|os.O_CREATE|os.O_TRUNC, 0o600)
	if err != nil {
		return "", "", err
	}
	defer keyOut.Close()
	if err := pem.Encode(keyOut, &pem.Block{Type: "EC PRIVATE KEY", Bytes: keyBytes}); err != nil {
		return "", "", err
	}
	return certPath, keyPath, nil
}

func fileExists(p string) bool {
	fi, err := os.Stat(p)
	return err == nil && !fi.IsDir()
}
