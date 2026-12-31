package main

import (
	"bytes"
	"crypto/subtle"
	"errors"
	"fmt"
	"log"
	"net"
	"net/http"
	"os"
	"regexp"
	"strings"
	"sync"
)

const (
	defaultTrustedProxyUserHeader = "X-Aimee-Forwarded-User"
	trustedProxySecretHeader      = "X-Aimee-Proxy-Secret"
	trustedProxyMinSecretBytes    = 32
	trustedProxyMaxSecretFileSize = 4096
)

var trustedProxyUsernameRe = regexp.MustCompile(`^[a-z_][a-z0-9_-]{0,31}$`)

// reservedTrustedProxyUsers lists host system accounts that a reverse proxy
// must never impersonate inside Aimee.
var reservedTrustedProxyUsers = map[string]bool{
	"aimee":           true,
	"root":            true,
	"nobody":          true,
	"daemon":          true,
	"bin":             true,
	"sys":             true,
	"sync":            true,
	"games":           true,
	"man":             true,
	"lp":              true,
	"mail":            true,
	"news":            true,
	"uucp":            true,
	"proxy":           true,
	"www-data":        true,
	"backup":          true,
	"list":            true,
	"irc":             true,
	"gnats":           true,
	"systemd-network": true,
	"systemd-resolve": true,
	"messagebus":      true,
	"_apt":            true,
}

type trustedProxyAuth struct {
	secret         []byte
	userHeader     string
	secretHeader   string
	activateMemory func(string) error

	activatedMu sync.Mutex
	activated   map[string]bool
	activating  map[string]chan struct{}
}

// loadTrustedProxyAuth loads and validates the host reverse-proxy shared secret
// file. Fails closed on symlinks, world-accessible permissions, unreadable
// files, or weak secrets (<32 bytes). Returns (nil, nil) when unconfigured.
func loadTrustedProxyAuth(cfg *config) (*trustedProxyAuth, error) {
	if cfg == nil || strings.TrimSpace(cfg.trustedProxySecretFile) == "" {
		return nil, nil
	}
	path := strings.TrimSpace(cfg.trustedProxySecretFile)
	info, err := os.Lstat(path)
	if err != nil {
		return nil, fmt.Errorf("trusted proxy secret file %q: %w", path, err)
	}
	if !info.Mode().IsRegular() {
		return nil, fmt.Errorf("trusted proxy secret file %q must be a regular non-symlink file", path)
	}
	if info.Mode().Perm()&0o007 != 0 {
		return nil, fmt.Errorf("trusted proxy secret file %q must not be world-accessible (mode %04o)", path, info.Mode().Perm())
	}
	if info.Size() > trustedProxyMaxSecretFileSize {
		return nil, fmt.Errorf("trusted proxy secret file %q exceeds %d byte bound", path, trustedProxyMaxSecretFileSize)
	}
	raw, err := os.ReadFile(path)
	if err != nil {
		return nil, fmt.Errorf("read trusted proxy secret file %q: %w", path, err)
	}
	secret := bytes.TrimSpace(raw)
	if len(secret) < trustedProxyMinSecretBytes {
		return nil, fmt.Errorf("trusted proxy secret file %q must contain at least %d bytes", path, trustedProxyMinSecretBytes)
	}
	userHeader := strings.TrimSpace(cfg.trustedProxyUserHeader)
	if userHeader == "" {
		userHeader = defaultTrustedProxyUserHeader
	}
	return &trustedProxyAuth{
		secret:         secret,
		userHeader:     userHeader,
		secretHeader:   trustedProxySecretHeader,
		activateMemory: activateTrustedProxyMemoryAccount,
		activated:      map[string]bool{},
		activating:     map[string]chan struct{}{},
	}, nil
}

func isLoopbackRemoteAddr(remoteAddr string) bool {
	addr := strings.TrimSpace(remoteAddr)
	if addr == "" {
		return false
	}
	host, _, err := net.SplitHostPort(addr)
	if err != nil {
		host = strings.Trim(addr, "[]")
	}
	ip := net.ParseIP(host)
	return ip != nil && ip.IsLoopback()
}

func validTrustedProxyUsername(raw string) (string, bool) {
	u := strings.TrimSpace(raw)
	if u == "" || strings.HasPrefix(u, "native-maintenance:") {
		return "", false
	}
	if !trustedProxyUsernameRe.MatchString(u) {
		return "", false
	}
	if reservedTrustedProxyUsers[u] {
		return "", false
	}
	return u, true
}

// Authenticate verifies that r arrived from loopback, carries the exact shared
// proxy secret in constant time, and supplies a valid non-reserved username.
func (t *trustedProxyAuth) Authenticate(r *http.Request) (string, bool) {
	if t == nil || r == nil || len(t.secret) == 0 {
		return "", false
	}
	if !isLoopbackRemoteAddr(r.RemoteAddr) {
		return "", false
	}
	provided := strings.TrimSpace(r.Header.Get(t.secretHeader))
	if len(provided) == 0 || subtle.ConstantTimeCompare([]byte(provided), t.secret) != 1 {
		return "", false
	}
	username, ok := validTrustedProxyUsername(r.Header.Get(t.userHeader))
	if !ok {
		return "", false
	}
	t.ensureMemoryAccount(username)
	return username, true
}

func (t *trustedProxyAuth) ensureMemoryAccount(username string) {
	if t == nil || t.activateMemory == nil || username == "" || username == "aimee" {
		return
	}
	// Coalesce concurrent initial requests for the same user (e.g. parallel SPA
	// boot fetches) so only one aimee-memory-activate-account subprocess runs.
	t.activatedMu.Lock()
	if t.activated[username] {
		t.activatedMu.Unlock()
		return
	}
	if wait, inFlight := t.activating[username]; inFlight {
		t.activatedMu.Unlock()
		<-wait
		return
	}
	if t.activating == nil {
		t.activating = map[string]chan struct{}{}
	}
	done := make(chan struct{})
	t.activating[username] = done
	t.activatedMu.Unlock()

	err := t.activateMemory(username)

	t.activatedMu.Lock()
	delete(t.activating, username)
	if err == nil {
		if t.activated == nil {
			t.activated = map[string]bool{}
		}
		t.activated[username] = true
	}
	close(done)
	t.activatedMu.Unlock()
	if err != nil {
		log.Printf("aimee-runtime-web: warning: trusted proxy memory account activation for %q: %v", username, err)
	}
}

// disabledIdentityStore is used when trusted-proxy auth is active and local PAM
// identity management is unavailable or intentionally bypassed.
type disabledIdentityStore struct{}

var errTrustedProxyOnly = errors.New("local password identity disabled in trusted proxy mode")

func (disabledIdentityStore) Authenticate(string, string) (bool, error) {
	return false, errTrustedProxyOnly
}
func (disabledIdentityStore) UpdatePassword(string, string, string) error {
	return errTrustedProxyOnly
}
func (disabledIdentityStore) List() ([]string, error) {
	return []string{}, nil
}
func (disabledIdentityStore) Exists(string) bool       { return false }
func (disabledIdentityStore) Create(string, string) error { return errTrustedProxyOnly }
func (disabledIdentityStore) Delete(string) error      { return errTrustedProxyOnly }
func (disabledIdentityStore) Lock(string) error        { return errTrustedProxyOnly }
