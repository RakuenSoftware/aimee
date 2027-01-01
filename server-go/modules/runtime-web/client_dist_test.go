package runtimeweb

import (
	"crypto/ed25519"
	"crypto/rand"
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func buildSignedFixture(t *testing.T, payload []byte, version string, commitTime int64) (
	ed25519.PublicKey, ed25519.PrivateKey, *httptest.Server, string,
) {
	t.Helper()
	pub, priv, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	artPath := filepath.Join(t.TempDir(), "aimee-linux-amd64")
	if err := os.WriteFile(artPath, payload, 0o755); err != nil {
		t.Fatal(err)
	}
	sum := sha256.Sum256(payload)
	manifest := ClientManifest{
		Version:        version,
		CommitTime:     commitTime,
		ReleaseChannel: "https://github.com/RakuenSoftware/aimee/releases",
		Platforms: map[string]ClientArtifactInfo{
			"linux-amd64": {SHA256: hex.EncodeToString(sum[:]), Size: int64(len(payload))},
		},
	}
	signed, err := SignClientManifest(manifest, priv)
	if err != nil {
		t.Fatal(err)
	}
	dist := NewClientDistributionServer(signed, map[string]string{"linux-amd64": artPath}, manifest.ReleaseChannel)
	mux := http.NewServeMux()
	dist.RegisterRoutes(mux)
	srv := httptest.NewServer(mux)
	t.Cleanup(srv.Close)
	return pub, priv, srv, artPath
}

func TestServerServedThinClientVerifiedInstallAndAllRefusalPaths(t *testing.T) {
	newBin := []byte("#!/bin/sh\necho testing-abc123\n")
	pub, _, srv, artPath := buildSignedFixture(t, newBin, "testing-abc123", 2000)

	// 1. Happy path: older client upgrades cleanly, version probe verified.
	installDir := t.TempDir()
	target := filepath.Join(installDir, "aimee")
	_ = os.WriteFile(target, []byte("old-binary"), 0o755)
	res, err := VerifyAndInstallFromServer(ClientUpdateOptions{
		ServerBaseURL:     srv.URL,
		Platform:          "linux-amd64",
		CurrentCommitTime: 1000,
		InstallPath:       target,
		TrustedKeys:       []ed25519.PublicKey{pub},
		VersionProbe:      func(string) (string, error) { return "testing-abc123", nil },
	})
	if err != nil || res.InstalledVersion != "testing-abc123" {
		t.Fatalf("expected successful upgrade, got res=%+v err=%v", res, err)
	}
	gotBytes, _ := os.ReadFile(target)
	if string(gotBytes) != string(newBin) {
		t.Fatalf("installed binary bytes mismatch")
	}

	// 2. Bad signature refused (different trusted pubkey); running client untouched.
	otherPub, _, _ := ed25519.GenerateKey(rand.Reader)
	_ = os.WriteFile(target, []byte("original-intact"), 0o755)
	_, err = VerifyAndInstallFromServer(ClientUpdateOptions{
		ServerBaseURL:     srv.URL,
		Platform:          "linux-amd64",
		CurrentCommitTime: 1000,
		InstallPath:       target,
		TrustedKeys:       []ed25519.PublicKey{otherPub},
	})
	if !errors.Is(err, ErrManifestBadSignature) {
		t.Fatalf("expected ErrManifestBadSignature, got %v", err)
	}
	if b, _ := os.ReadFile(target); string(b) != "original-intact" {
		t.Fatal("failed signature check mutated existing client binary")
	}

	// 3. Monotonic rollback refusal (older commit_time).
	_, err = VerifyAndInstallFromServer(ClientUpdateOptions{
		ServerBaseURL:     srv.URL,
		Platform:          "linux-amd64",
		CurrentCommitTime: 2500,
		InstallPath:       target,
		TrustedKeys:       []ed25519.PublicKey{pub},
	})
	if !errors.Is(err, ErrManifestDowngrade) {
		t.Fatalf("expected ErrManifestDowngrade, got %v", err)
	}

	// 4. Platform honesty: macOS client against Linux server gets explicit refusal + release channel.
	resMac, err := VerifyAndInstallFromServer(ClientUpdateOptions{
		ServerBaseURL:     srv.URL,
		Platform:          "darwin-arm64",
		CurrentCommitTime: 1000,
		InstallPath:       target,
		TrustedKeys:       []ed25519.PublicKey{pub},
	})
	if !errors.Is(err, ErrPlatformUnavailable) || !strings.Contains(resMac.ReleaseChannel, "releases") {
		t.Fatalf("expected explicit platform unavailable with release channel, got res=%+v err=%v", resMac, err)
	}
	// Also verify direct download returns 404 with explicit message.
	dlResp, err := http.Get(srv.URL + "/v1/client/download?platform=windows-amd64")
	if err != nil || dlResp.StatusCode != http.StatusNotFound {
		t.Fatalf("expected 404 for windows-amd64, got status=%v err=%v", dlResp.StatusCode, err)
	}
	_ = dlResp.Body.Close()

	// 5. Non-writable install path refused without escalation.
	roDir := t.TempDir()
	roTarget := filepath.Join(roDir, "aimee")
	_ = os.WriteFile(roTarget, []byte("locked"), 0o555)
	_ = os.Chmod(roDir, 0o555)
	defer func() { _ = os.Chmod(roDir, 0o755) }()
	_, err = VerifyAndInstallFromServer(ClientUpdateOptions{
		ServerBaseURL:     srv.URL,
		Platform:          "linux-amd64",
		CurrentCommitTime: 1000,
		InstallPath:       roTarget,
		TrustedKeys:       []ed25519.PublicKey{pub},
	})
	if !errors.Is(err, ErrInstallPathNotWritable) {
		t.Fatalf("expected ErrInstallPathNotWritable, got %v", err)
	}

	// 6. Tampered artifact bytes after signing refused by SHA-256 check.
	_ = os.WriteFile(artPath, []byte("tampered-payload-bytes!!"), 0o755)
	_, err = VerifyAndInstallFromServer(ClientUpdateOptions{
		ServerBaseURL:     srv.URL,
		Platform:          "linux-amd64",
		CurrentCommitTime: 1000,
		InstallPath:       target,
		TrustedKeys:       []ed25519.PublicKey{pub},
	})
	if !errors.Is(err, ErrArtifactDigestMismatch) {
		t.Fatalf("expected ErrArtifactDigestMismatch, got %v", err)
	}
}
