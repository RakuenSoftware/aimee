package runtimeweb

import (
	"crypto/ed25519"
	"crypto/sha256"
	"encoding/base64"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/http"
	"os"
	"path/filepath"
	"sort"
	"strings"
)

// ClientArtifactInfo describes one downloadable thin-client binary.
type ClientArtifactInfo struct {
	SHA256 string `json:"sha256"`
	Size   int64  `json:"size"`
}

// ClientManifest is the signed manifest served by GET /v1/client/manifest.
// The server is a transport only: manifests are signed offline/in CI with a
// release key the Runtime never holds.
type ClientManifest struct {
	Version        string                        `json:"version"`
	CommitTime     int64                         `json:"commit_time"`
	ReleaseChannel string                        `json:"release_channel,omitempty"`
	Platforms      map[string]ClientArtifactInfo `json:"platforms"`
	Signature      string                        `json:"signature"` // base64 Ed25519 over canonical payload
}

var (
	ErrManifestBadSignature    = errors.New("clientdist: manifest signature verification failed")
	ErrManifestDowngrade       = errors.New("clientdist: refusing older build (commit_time rollback)")
	ErrPlatformUnavailable     = errors.New("clientdist: no artifact available for platform")
	ErrArtifactDigestMismatch  = errors.New("clientdist: downloaded artifact SHA-256 mismatch")
	ErrInstallPathNotWritable  = errors.New("clientdist: install path is not writable by current user (never escalating)")
	ErrArtifactVersionMismatch = errors.New("clientdist: downloaded binary reported unexpected version")
)

type canonicalManifestPayload struct {
	Version        string                        `json:"version"`
	CommitTime     int64                         `json:"commit_time"`
	ReleaseChannel string                        `json:"release_channel,omitempty"`
	Platforms      map[string]ClientArtifactInfo `json:"platforms"`
}

// CanonicalManifestBytes produces the deterministic byte slice signed by the
// release Ed25519 key.
func CanonicalManifestBytes(m ClientManifest) ([]byte, error) {
	// json.Marshal sorts map keys deterministically in Go.
	return json.Marshal(canonicalManifestPayload{
		Version:        m.Version,
		CommitTime:     m.CommitTime,
		ReleaseChannel: m.ReleaseChannel,
		Platforms:      m.Platforms,
	})
}

// SignClientManifest signs a manifest with the offline CI release private key.
func SignClientManifest(m ClientManifest, priv ed25519.PrivateKey) (ClientManifest, error) {
	payload, err := CanonicalManifestBytes(m)
	if err != nil {
		return ClientManifest{}, err
	}
	sig := ed25519.Sign(priv, payload)
	m.Signature = base64.StdEncoding.EncodeToString(sig)
	return m, nil
}

// VerifyClientManifestSignature verifies the manifest signature against any
// trusted release public key (supporting overlap windows during key rotation).
func VerifyClientManifestSignature(m ClientManifest, trustedKeys []ed25519.PublicKey) error {
	if len(trustedKeys) == 0 || strings.TrimSpace(m.Signature) == "" {
		return ErrManifestBadSignature
	}
	sig, err := base64.StdEncoding.DecodeString(m.Signature)
	if err != nil || len(sig) != ed25519.SignatureSize {
		return ErrManifestBadSignature
	}
	payload, err := CanonicalManifestBytes(m)
	if err != nil {
		return ErrManifestBadSignature
	}
	for _, pub := range trustedKeys {
		if len(pub) == ed25519.PublicKeySize && ed25519.Verify(pub, payload, sig) {
			return nil
		}
	}
	return ErrManifestBadSignature
}

// ClientDistributionServer serves GET /v1/client/manifest and
// GET /v1/client/download?platform=<asset> from pre-signed artifacts without
// holding any signing key.
type ClientDistributionServer struct {
	manifest       ClientManifest
	artifactPaths  map[string]string
	releaseChannel string
}

func NewClientDistributionServer(manifest ClientManifest, artifactPaths map[string]string, releaseChannel string) *ClientDistributionServer {
	if releaseChannel == "" {
		releaseChannel = "https://github.com/RakuenSoftware/aimee/releases"
	}
	if manifest.ReleaseChannel == "" {
		manifest.ReleaseChannel = releaseChannel
	}
	return &ClientDistributionServer{
		manifest:       manifest,
		artifactPaths:  artifactPaths,
		releaseChannel: releaseChannel,
	}
}

func (s *ClientDistributionServer) RegisterRoutes(mux *http.ServeMux) {
	mux.HandleFunc("/v1/client/manifest", s.handleManifest)
	mux.HandleFunc("/v1/client/download", s.handleDownload)
}

func (s *ClientDistributionServer) handleManifest(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodGet {
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}
	w.Header().Set("Content-Type", "application/json")
	_ = json.NewEncoder(w).Encode(s.manifest)
}

func (s *ClientDistributionServer) handleDownload(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodGet {
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}
	platform := strings.TrimSpace(r.URL.Query().Get("platform"))
	filePath, ok := s.artifactPaths[platform]
	if !ok {
		avail := make([]string, 0, len(s.manifest.Platforms))
		for k := range s.manifest.Platforms {
			avail = append(avail, k)
		}
		sort.Strings(avail)
		w.Header().Set("Content-Type", "application/json")
		w.WriteHeader(http.StatusNotFound)
		_ = json.NewEncoder(w).Encode(map[string]any{
			"error":               "no artifact for your platform",
			"requested_platform":  platform,
			"available_platforms": avail,
			"release_channel":     s.releaseChannel,
		})
		return
	}
	f, err := os.Open(filePath)
	if err != nil {
		http.Error(w, "artifact unavailable", http.StatusInternalServerError)
		return
	}
	defer func() { _ = f.Close() }()
	w.Header().Set("Content-Type", "application/octet-stream")
	_, _ = io.Copy(w, f)
}

// ClientUpdateOptions configures client-side verification and installation.
type ClientUpdateOptions struct {
	ServerBaseURL     string
	Platform          string
	CurrentCommitTime int64
	InstallPath       string
	TrustedKeys       []ed25519.PublicKey
	HTTPClient        *http.Client
	// VersionProbe optionally inspects the downloaded staged binary and returns
	// its self-reported version string before atomic replacement.
	VersionProbe func(stagedPath string) (string, error)
}

// ClientUpdateResult describes a verified client update or manual guidance.
type ClientUpdateResult struct {
	InstalledVersion string
	CommitTime       int64
	SHA256           string
	ReleaseChannel   string
}

// VerifyAndInstallFromServer fetches the manifest, verifies signature BEFORE
// checking digest, enforces monotonic commit_time, verifies platform presence,
// verifies SHA-256, checks version probe, and refuses non-writable install
// paths without privilege escalation.
func VerifyAndInstallFromServer(opts ClientUpdateOptions) (ClientUpdateResult, error) {
	httpClient := opts.HTTPClient
	if httpClient == nil {
		httpClient = http.DefaultClient
	}
	base := strings.TrimRight(opts.ServerBaseURL, "/")

	resp, err := httpClient.Get(base + "/v1/client/manifest")
	if err != nil {
		return ClientUpdateResult{}, fmt.Errorf("fetch manifest: %w", err)
	}
	defer func() { _ = resp.Body.Close() }()
	if resp.StatusCode != http.StatusOK {
		return ClientUpdateResult{}, fmt.Errorf("manifest HTTP %d", resp.StatusCode)
	}
	var manifest ClientManifest
	if err := json.NewDecoder(resp.Body).Decode(&manifest); err != nil {
		return ClientUpdateResult{}, fmt.Errorf("decode manifest: %w", err)
	}

	// 1. Signature BEFORE installation or digest, always.
	if err := VerifyClientManifestSignature(manifest, opts.TrustedKeys); err != nil {
		return ClientUpdateResult{}, err
	}

	// 2. Monotonic commit_time: refuse older or equal builds.
	if manifest.CommitTime <= opts.CurrentCommitTime {
		return ClientUpdateResult{}, fmt.Errorf("%w: manifest=%d current=%d",
			ErrManifestDowngrade, manifest.CommitTime, opts.CurrentCommitTime)
	}

	// 3. Platform honesty: report missing platform explicitly with release channel.
	artInfo, ok := manifest.Platforms[opts.Platform]
	if !ok {
		return ClientUpdateResult{ReleaseChannel: manifest.ReleaseChannel}, fmt.Errorf(
			"%w: %s (use release channel %s)", ErrPlatformUnavailable, opts.Platform, manifest.ReleaseChannel)
	}

	// 4. Never escalate privileges: verify install directory & target writability.
	installDir := filepath.Dir(opts.InstallPath)
	if !isWritableInstallTarget(opts.InstallPath, installDir) {
		return ClientUpdateResult{}, fmt.Errorf(
			"%w: install manually into %s", ErrInstallPathNotWritable, opts.InstallPath)
	}

	// 5. Download bytes and verify SHA-256 against the signed manifest.
	dlResp, err := httpClient.Get(base + "/v1/client/download?platform=" + opts.Platform)
	if err != nil {
		return ClientUpdateResult{}, fmt.Errorf("download artifact: %w", err)
	}
	defer func() { _ = dlResp.Body.Close() }()
	if dlResp.StatusCode != http.StatusOK {
		return ClientUpdateResult{}, fmt.Errorf("download HTTP %d", dlResp.StatusCode)
	}
	data, err := io.ReadAll(dlResp.Body)
	if err != nil {
		return ClientUpdateResult{}, fmt.Errorf("read artifact: %w", err)
	}
	sum := sha256.Sum256(data)
	gotHex := hex.EncodeToString(sum[:])
	if !strings.EqualFold(gotHex, artInfo.SHA256) || int64(len(data)) != artInfo.Size {
		return ClientUpdateResult{}, fmt.Errorf("%w: got %s (%d bytes), want %s (%d bytes)",
			ErrArtifactDigestMismatch, gotHex, len(data), artInfo.SHA256, artInfo.Size)
	}

	// 6. Stage inside install directory, optionally verify reported version, then atomic rename.
	tmpFile, err := os.CreateTemp(installDir, ".aimee-update-*")
	if err != nil {
		return ClientUpdateResult{}, fmt.Errorf("%w: %v", ErrInstallPathNotWritable, err)
	}
	tmpPath := tmpFile.Name()
	cleanup := true
	defer func() {
		if cleanup {
			_ = os.Remove(tmpPath)
		}
	}()
	if _, err := tmpFile.Write(data); err != nil {
		_ = tmpFile.Close()
		return ClientUpdateResult{}, err
	}
	if err := tmpFile.Chmod(0o755); err != nil {
		_ = tmpFile.Close()
		return ClientUpdateResult{}, err
	}
	if err := tmpFile.Close(); err != nil {
		return ClientUpdateResult{}, err
	}

	if opts.VersionProbe != nil {
		reported, err := opts.VersionProbe(tmpPath)
		if err != nil || strings.TrimSpace(reported) != manifest.Version {
			return ClientUpdateResult{}, fmt.Errorf("%w: got %q (err=%v), want %q",
				ErrArtifactVersionMismatch, reported, err, manifest.Version)
		}
	}

	if err := os.Rename(tmpPath, opts.InstallPath); err != nil {
		return ClientUpdateResult{}, fmt.Errorf("%w: %v", ErrInstallPathNotWritable, err)
	}
	cleanup = false
	return ClientUpdateResult{
		InstalledVersion: manifest.Version,
		CommitTime:       manifest.CommitTime,
		SHA256:           gotHex,
		ReleaseChannel:   manifest.ReleaseChannel,
	}, nil
}

func isWritableInstallTarget(installPath, dir string) bool {
	if fi, err := os.Stat(installPath); err == nil {
		if fi.Mode().Perm()&0o200 == 0 {
			return false
		}
	}
	probe, err := os.CreateTemp(dir, ".aimee-writecheck-*")
	if err != nil {
		return false
	}
	name := probe.Name()
	_ = probe.Close()
	_ = os.Remove(name)
	return true
}
