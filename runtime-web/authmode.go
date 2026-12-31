package main

import (
	"context"
	"encoding/json"
	"io"
	"net/http"
	"os"
	"strings"
	"sync"
	"time"
)

const (
	authModePAM          = "pam"
	authModeOIDC         = "oidc"
	authModeTrustedProxy = "trusted_proxy"
)

// authModeTTL keeps the wizard responsive without re-asking the kb on every
// request. Short, because an operator who has just pointed the appliance at an
// OIDC kb should not have to wait for a long cache to expire before the account
// step disappears.
const authModeTTL = 30 * time.Second

// authModeResolver reports which login flow this appliance offers.
//
// The kb owns the answer: GET /v1/identity/auth-mode returns "oidc" when an
// issuer is configured and "pam" otherwise. Before a kb is connected there is no
// issuer to ask about, so the answer is PAM — which is what makes the wizard's
// first login possible at all.
//
// Every failure resolves to PAM. A kb that is unreachable, slow, or serving
// nonsense must not strand the operator on a login flow nobody can complete;
// PAM is the mode that always has a local answer. The kb makes the same choice
// for a configured-but-broken OIDC profile.
type authModeResolver struct {
	fetch func(ctx context.Context) (string, error)

	mu        sync.Mutex
	refreshMu sync.Mutex
	cached    string
	cachedAt  time.Time
	now       func() time.Time
}

func newAuthModeResolver() *authModeResolver {
	return &authModeResolver{fetch: fetchKBAuthMode, now: time.Now}
}

func (r *authModeResolver) Mode(ctx context.Context) string {
	// Nil-safe: this gate sits in front of account management, and a caller that
	// holds no resolver must fall back to the baseline rather than panic a
	// request on its way to a decision.
	if r == nil {
		return authModePAM
	}
	if r.now == nil {
		r.now = time.Now
	}
	r.mu.Lock()
	if r.cached != "" && r.now().Sub(r.cachedAt) < authModeTTL {
		mode := r.cached
		r.mu.Unlock()
		return mode
	}
	r.mu.Unlock()

	r.refreshMu.Lock()
	defer r.refreshMu.Unlock()
	r.mu.Lock()
	if r.cached != "" && r.now().Sub(r.cachedAt) < authModeTTL {
		mode := r.cached
		r.mu.Unlock()
		return mode
	}
	r.mu.Unlock()

	mode := authModePAM
	if r.fetch != nil {
		if got, err := r.fetch(ctx); err == nil && got == authModeOIDC {
			mode = authModeOIDC
		}
	}

	r.mu.Lock()
	r.cached, r.cachedAt = mode, r.now()
	r.mu.Unlock()
	return mode
}

// oidc reports whether the connected kb owns identity, in which case this
// appliance must not offer local account management at all.
func (r *authModeResolver) oidc(ctx context.Context) bool {
	return r != nil && r.Mode(ctx) == authModeOIDC
}

func kbBaseURL() string {
	return strings.TrimRight(strings.TrimSpace(os.Getenv("AIMEE_KB_API_URL")), "/")
}

var authModeHTTPClient = &http.Client{
	Timeout: 3 * time.Second,
	CheckRedirect: func(*http.Request, []*http.Request) error {
		return http.ErrUseLastResponse
	},
}

func fetchKBAuthMode(ctx context.Context) (string, error) {
	base := kbBaseURL()
	if base == "" {
		// No kb connected yet — the wizard's own first-run state.
		return authModePAM, nil
	}
	ctx, cancel := context.WithTimeout(ctx, 3*time.Second)
	defer cancel()
	req, err := http.NewRequestWithContext(ctx, http.MethodGet, base+"/v1/identity/auth-mode", nil)
	if err != nil {
		return "", err
	}
	resp, err := authModeHTTPClient.Do(req)
	if err != nil {
		return "", err
	}
	defer func() {
		_, _ = io.Copy(io.Discard, io.LimitReader(resp.Body, 64<<10))
		resp.Body.Close()
	}()
	if resp.StatusCode != http.StatusOK {
		return authModePAM, nil
	}
	var payload struct {
		Mode string `json:"mode"`
	}
	if err := json.NewDecoder(io.LimitReader(resp.Body, 64<<10)).Decode(&payload); err != nil {
		return "", err
	}
	if payload.Mode == authModeOIDC {
		return authModeOIDC, nil
	}
	return authModePAM, nil
}

func (s *server) effectiveAuthMode(ctx context.Context) string {
	if s != nil && s.trustedProxy != nil {
		return authModeTrustedProxy
	}
	if s == nil {
		return authModePAM
	}
	return s.authMode.Mode(ctx)
}

// handleAuthMode lets the wizard ask which flow it is in, so it can hide the
// "create your account" step under OIDC or trusted proxy auth rather than
// offering an action the server will refuse.
func (s *server) handleAuthMode(w http.ResponseWriter, r *http.Request) {
	w.Header().Set("Content-Type", "application/json")
	_ = json.NewEncoder(w).Encode(map[string]string{"mode": s.effectiveAuthMode(r.Context())})
}

// requireLocalAccounts refuses local account management when the host proxy or
// connected kb owns identity. Under OIDC or trusted proxy auth, the upstream
// identity provider is the only place accounts are created, so a local one
// would be a parallel way in that bypasses upstream policy.
// Returns true when the request was refused.
func (s *server) requireLocalAccounts(w http.ResponseWriter, r *http.Request) bool {
	if s != nil && s.trustedProxy != nil {
		writeJSONError(w, http.StatusConflict,
			"this instance uses trusted proxy authentication; accounts are managed by the host")
		return true
	}
	if !s.authMode.oidc(r.Context()) {
		return false
	}
	writeJSONError(w, http.StatusConflict,
		"this appliance uses OIDC; accounts are managed by the identity provider")
	return true
}
