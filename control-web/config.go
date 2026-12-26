package main

import (
	"encoding/json"
	"fmt"
	"io"
	"net/http"
	"os"
	"strings"
)

// config holds the console's runtime configuration. It is assembled from flags and
// environment, then validated (cred-file permissions, OIDC file presence) before
// the server starts. The console is default-off: it only runs when explicitly
// launched with a cred file, and binds to localhost unless told otherwise.
type config struct {
	addr        string // listen address (default 127.0.0.1:8744)
	kbBaseURL   string // aimee-kb /v1 base, e.g. https://aimee-kb:8741
	credFile    string // path to the console-admin bearer (mode 0600)
	consoleHome string // state dir: session db + break-glass flag live here
	spaPath     string // built console SPA (dist-console/index.html)
	certFile    string // TLS cert (auto-generated if empty)
	keyFile     string // TLS key
	oidc        oidcConfig
}

// oidcConfig is the read-only OIDC verifier config for S0 (loaded from a file).
// S2b replaces the source of truth with a KB_STORE-backed, editable config; the shape
// is kept identical so the parity test against auth_oidc.c holds across both.
type oidcConfig struct {
	Issuer      string   `json:"issuer"`
	Audience    string   `json:"audience"`
	JWKSURL     string   `json:"jwks_url"`
	AdminClaim  string   `json:"admin_claim"`  // claim name, e.g. "groups" or "aimee_role"
	AdminValues []string `json:"admin_values"` // any of these values grants console access
}

// loadCred reads the console-admin bearer from credFile, refusing to run if the
// file is group/world-readable (0600 contract) — a stolen or over-shared cred is
// full console-admin access, so this is fail-closed.
func (c *config) loadCred() (string, error) {
	if os.Getenv("CONTROL_WEB_CRED") != "" {
		return "", fmt.Errorf("inline CONTROL_WEB_CRED env is disallowed; use CONTROL_WEB_CRED_FILE (mode 0600)")
	}
	if c.credFile == "" {
		return "", fmt.Errorf("no console-admin credential: set CONTROL_WEB_CRED_FILE")
	}
	fi, err := os.Stat(c.credFile)
	if err != nil {
		return "", fmt.Errorf("cred file: %w", err)
	}
	if fi.Mode().Perm()&0o077 != 0 {
		return "", fmt.Errorf("cred file %s is group/world-accessible (mode %o); require 0600", c.credFile, fi.Mode().Perm())
	}
	b, err := os.ReadFile(c.credFile)
	if err != nil {
		return "", fmt.Errorf("cred file: %w", err)
	}
	tok := strings.TrimSpace(string(b))
	if tok == "" {
		return "", fmt.Errorf("cred file %s is empty", c.credFile)
	}
	return tok, nil
}

// loadOIDC reads the read-only OIDC config file if present. A missing file is not
// an error: the console then serves break-glass-only (see auth.go), which is the
// documented recovery posture before OIDC is configured.
func (c *config) loadOIDC(path string) error {
	if path == "" {
		return nil
	}
	b, err := os.ReadFile(path)
	if err != nil {
		if os.IsNotExist(err) {
			return nil
		}
		return err
	}
	return json.Unmarshal(b, &c.oidc)
}

// fetchOIDCFromKB populates the OIDC config from the kb's KB_STORE-backed
// /v1/config/oidc (S2b) when no local file configured it. The console reads this
// once at startup; restart the console to re-apply an edited config. Best-effort:
// a failure just leaves the console break-glass-only.
func (c *config) fetchOIDCFromKB(kbBase, bearer string, client *http.Client) {
	d, ok := fetchOIDCConfigFromKB(kbBase, bearer, client)
	if ok {
		c.oidc = d
	}
}

func fetchOIDCConfigFromKB(kbBase, bearer string, client *http.Client) (oidcConfig, bool) {
	req, err := http.NewRequest("GET", strings.TrimRight(kbBase, "/")+"/v1/config/oidc", nil)
	if err != nil {
		return oidcConfig{}, false
	}
	req.Header.Set("Authorization", "Bearer "+bearer)
	resp, err := client.Do(req)
	if err != nil {
		return oidcConfig{}, false
	}
	defer resp.Body.Close()
	if resp.StatusCode != 200 {
		return oidcConfig{}, false
	}
	var d struct {
		Issuer      string   `json:"issuer"`
		Audience    string   `json:"audience"`
		JWKSURL     string   `json:"jwks_url"`
		AdminClaim  string   `json:"admin_claim"`
		AdminValues []string `json:"admin_values"`
		Configured  bool     `json:"configured"`
	}
	payload, err := io.ReadAll(io.LimitReader(resp.Body, (1<<20)+1))
	if err != nil || len(payload) > 1<<20 || json.Unmarshal(payload, &d) != nil || !d.Configured {
		return oidcConfig{}, false
	}
	return oidcConfig{
		Issuer: d.Issuer, Audience: d.Audience, JWKSURL: d.JWKSURL,
		AdminClaim: d.AdminClaim, AdminValues: d.AdminValues,
	}, true
}

func (c *config) oidcAlignedWith(active oidcConfig) bool {
	return c.oidcConfigured() && c.oidc.Issuer == active.Issuer &&
		c.oidc.Audience == active.Audience
}

func (c *config) fleetOIDCAligned(kbBase, bearer string, client *http.Client) bool {
	active, ok := fetchOIDCConfigFromKB(kbBase, bearer, client)
	return ok && c.oidcAlignedWith(active)
}

// oidcConfigured reports whether OIDC login is available (vs break-glass-only).
// Audience is required: without it, audience validation would be silently
// skipped and a token minted for any other relying party by the same IdP would
// be accepted. A half-configured OIDC block therefore stays break-glass-only.
func (c *config) oidcConfigured() bool {
	return c.oidc.Issuer != "" && c.oidc.JWKSURL != "" && c.oidc.AdminClaim != "" &&
		c.oidc.Audience != "" && len(c.oidc.AdminValues) > 0
}
