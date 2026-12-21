package main

import (
	"crypto"
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/tls"
	"crypto/x509"
	"crypto/x509/pkix"
	"database/sql"
	"encoding/json"
	"encoding/pem"
	"errors"
	"fmt"
	"log"
	"math/big"
	"net"
	"net/http"
	"os"
	"path/filepath"
	"strings"
	"sync/atomic"
	"time"

	_ "github.com/mattn/go-sqlite3"

	"github.com/RakuenSoftware/smoothgui/auth"
)

type server struct {
	// Startup-only strictness; native readiness may strengthen it per request.
	originalInputMode     bool
	originalInputContract atomic.Uint32
	cfg                   *config
	db                    *sql.DB
	sessions              sessionStore
	rl                    *auth.RateLimiter
	accounts              setupAccountSystem
	identity              webchatIdentityStore
	authMode              *authModeResolver
	trustedProxy          *trustedProxyAuth
	spaCSP                string
	loginCSP              string
}

func run(cfg *config) error {
	if err := initSPA(cfg); err != nil {
		return fmt.Errorf("spa: %w", err)
	}

	db, err := openDB(cfg.dbPath)
	if err != nil {
		return fmt.Errorf("open db: %w", err)
	}

	if err := applyChannelMigrations(db); err != nil {
		return fmt.Errorf("channel migrations: %w", err)
	}

	if err := applyChatSessionMigrations(db); err != nil {
		return fmt.Errorf("chat session migrations: %w", err)
	}

	trustedProxy, err := loadTrustedProxyAuth(cfg)
	if err != nil {
		return fmt.Errorf("trusted proxy auth: %w", err)
	}

	vault := &commandWebchatVault{}
	// Dashboard logins are LOCAL PAM unless a host reverse proxy owns identity.
	// The wizard's first login has to work before any kb exists to ask about
	// OIDC, so PAM is the baseline rather than a separate credential store; a kb
	// that advertises OIDC takes over afterwards.
	//
	// Startup no longer fails on an empty roster. First boot legitimately has no
	// managed account until the entrypoint provisions one, and refusing to start
	// turned that into a crash loop that took the C plane down with it.
	var (
		accountSys setupAccountSystem
		identStore webchatIdentityStore
	)
	if trustedProxy != nil {
		accountSys = disabledIdentityStore{}
		identStore = disabledIdentityStore{}
	} else {
		identities, err := newPAMAccounts(cfg.pamService, webchatLoginGroup)
		if err != nil {
			return fmt.Errorf("webchat PAM identity: %w", err)
		}
		accountSys = identities
		identStore = identities
	}
	sessions, err := newSignedSessionStore(db, vault, 24*time.Hour)
	if err != nil {
		return fmt.Errorf("Vault session store: %w", err)
	}
	rl := auth.NewRateLimiter(db, 10, 15*time.Minute)

	s := &server{
		originalInputMode: cfg.requireOriginalInput,
		cfg:               cfg,
		db:                db,
		sessions:          sessions,
		rl:                rl,
		authMode:          newAuthModeResolver(),
		trustedProxy:      trustedProxy,
		accounts:          accountSys,
		identity:          identStore,
		spaCSP:            contentSecurityPolicy(spaHTML),
		loginCSP:          contentSecurityPolicy([]byte(loginHTML)),
	}

	mux := http.NewServeMux()
	s.registerRoutes(mux)
	handler := s.securityHeaders(mux)

	addr := cfg.listenAddr()

	if !cfg.tlsEnabled() {
		log.Printf("aimee-runtime-web: http on %s", addr)
		return http.ListenAndServe(addr, handler)
	}

	tlsCert, err := ensureTLSCertificate(cfg, vault)
	if err != nil {
		return fmt.Errorf("tls: %w", err)
	}

	tlsCfg := &tls.Config{
		Certificates: []tls.Certificate{tlsCert},
		MinVersion:   tls.VersionTLS12,
	}

	srv := &http.Server{
		Addr:      addr,
		Handler:   handler,
		TLSConfig: tlsCfg,
	}

	log.Printf("aimee-runtime-web: https on %s", addr)
	return srv.ListenAndServeTLS("", "")
}

func (s *server) registerRoutes(mux *http.ServeMux) {
	// Auth routes (no session required)
	mux.HandleFunc("/login", s.handleLogin)
	mux.HandleFunc("/logout", s.handleLogout)
	mux.HandleFunc("/api/auth/login", s.handleAuthLogin)
	mux.HandleFunc("/api/auth/logout", s.handleAuthLogout)
	mux.HandleFunc("/v1/model", s.handleOpenAIModels)
	mux.HandleFunc("/v1/models", s.handleOpenAIModels)
	// OpenAI inference surface, proxied to aimee-server's real /v1 endpoints
	// (streaming-capable). The webchat bearer gates access; the UDS hop is trusted.
	mux.HandleFunc("/v1/chat/completions", s.handleOpenAIChatCompletions)
	mux.HandleFunc("/v1/completions", s.openAIProxyHandler("/v1/completions"))
	mux.HandleFunc("/v1/responses", s.openAIProxyHandler("/v1/responses"))
	mux.HandleFunc("/v1/embeddings", s.openAIProxyHandler("/v1/embeddings"))
	// Memory Center uses the canonical /v1 spellings. These are browser-session
	// routes, not the public bearer API: forward the authenticated webuser over
	// the kernel-attested UDS boundary for scoping and audit attribution.
	mux.HandleFunc("/v1/memory/get", s.requireAuth(s.memoryProxyHandler("/v1/memory/get")))
	mux.HandleFunc("/v1/memory/correction_proposals", s.requireAuth(s.memoryProxyHandler("/v1/memory/correction_proposals")))
	mux.HandleFunc("/v1/memory/review_correction", s.requireAuth(s.memoryProxyHandler("/v1/memory/review_correction")))
	mux.HandleFunc("/v1/memory/delete", s.requireAuth(s.memoryProxyHandler("/v1/memory/delete")))
	mux.HandleFunc("/v1/memory/review", s.requireAuth(s.memoryProxyHandler("/v1/memory/review")))
	mux.HandleFunc("/v1/memory/reject", s.requireAuth(s.memoryProxyHandler("/v1/memory/reject")))
	mux.HandleFunc("/v1/memory/restore", s.requireAuth(s.memoryProxyHandler("/v1/memory/restore")))

	// Deployment profile discovery (used by embedded SmoothGUI hosts such as SmoothLLM)
	mux.HandleFunc("/api/deployment/profile", s.requireAuth(s.handleDeploymentProfile))

	// SPA pages (session required -> redirect to login). Keep this list in sync
	// with frontend/src/App.tsx: client-side navigation can hide a missing server
	// route until a bookmark or hard refresh turns it into a 404.
	mux.HandleFunc("/", s.requireAuth(s.handleRoot))
	for _, path := range []string{
		"/dashboard", "/logs", "/providers", "/models", "/agents", "/delegates",
		"/personas", "/roles", "/memory", "/settings",
	} {
		mux.HandleFunc(path, s.requireAuth(s.handleSPA))
	}
	s.registerRouteOrDisable(mux, "/chat", "webchat", s.requireAuth(s.handleSPA))
	s.registerRouteOrDisable(mux, "/editor", "editor", s.requireAuth(s.handleSPA))
	s.registerRouteOrDisable(mux, "/edit-workflows", "workflows", s.requireAuth(s.handleSPA))
	s.registerRouteOrDisable(mux, "/workflow-actions", "workflows", s.requireAuth(s.handleSPA))
	s.registerRouteOrDisable(mux, "/roundtable", "roundtable", s.requireAuth(s.handleSPA))
	s.registerRouteOrDisable(mux, "/projects", "projects", s.requireAuth(s.handleSPA))
	s.registerRouteOrDisable(mux, "/graph", "graph", s.requireAuth(s.handleSPA))

	// In-app VSCode (code-server) reverse-proxy (disabled in embedded profile).
	s.registerRouteOrDisable(mux, "/vscode", "editor", s.requireAuth(s.handleVSCode))
	s.registerRouteOrDisable(mux, "/vscode/", "editor", s.requireAuth(s.handleVSCode))

	// Chat API (session required; interactive webchat routes disabled in embedded profile)
	s.registerRouteOrDisable(mux, "/api/chat/send", "webchat", s.requireAuth(s.handleChatSend))
	s.registerRouteOrDisable(mux, "/api/chat/live", "webchat", s.requireAuth(s.handleChatLive))
	s.registerRouteOrDisable(mux, "/api/chat/cancel", "webchat", s.requireAuth(s.handleChatCancel))
	s.registerRouteOrDisable(mux, "/api/chat/interrupt", "webchat", s.requireAuth(s.handleChatInterrupt))
	s.registerRouteOrDisable(mux, "/api/chat/control-reply", "webchat", s.requireAuth(s.handleChatControlReply))
	mux.HandleFunc("/api/chat/session", s.requireAuth(s.handleChatSession))
	s.registerRouteOrDisable(mux, "/api/chat/projects", "projects", s.requireAuth(s.handleChatProjects))
	mux.HandleFunc("/api/chat/bootstrap-status", s.requireAuth(s.handleBootstrapStatus))
	mux.HandleFunc("/api/chat/init-rules", s.requireAuth(s.handleChatInitRules))
	mux.HandleFunc("/api/chat/skills", s.requireAuth(s.handleChatSkills))
	mux.HandleFunc("/api/chat/skill", s.requireAuth(s.handleChatSkill))
	mux.HandleFunc("/api/chat/personas", s.requireAuth(s.handleChatPersonas))
	mux.HandleFunc("/api/chat/personas/", s.requireAuth(s.handleChatPersonaItem))
	mux.HandleFunc("/api/chat/persona", s.requireAuth(s.handleChatPersona))
	mux.HandleFunc("/api/chat/primary", s.requireAuth(s.handleChatPrimary))
	mux.HandleFunc("/api/settings", s.requireAuth(s.handleSettings))
	// Full typed config surface for the Settings page.
	mux.HandleFunc("/api/config", s.requireAuth(s.handleConfigAll))
	mux.HandleFunc("/api/config/set", s.requireAuth(s.handleConfigSet))
	s.registerRouteOrDisable(mux, "/api/chat/attach", "webchat", s.requireAuth(s.handleChatAttach))
	s.registerRouteOrDisable(mux, "/api/chat/detach", "webchat", s.requireAuth(s.handleChatDetach))
	s.registerRouteOrDisable(mux, "/api/chat/session-events", "webchat", s.requireAuth(s.handleChatSessionEvents))
	s.registerRouteOrDisable(mux, "/api/chat/prompt-tier", "webchat", s.requireAuth(s.handleChatPromptTier))
	s.registerRouteOrDisable(mux, "/api/chat/clear", "webchat", s.requireAuth(s.handleChatClear))
	s.registerRouteOrDisable(mux, "/api/chat/threads", "webchat", s.requireAuth(s.handleChatThreads))
	s.registerRouteOrDisable(mux, "/api/chat/sessions", "webchat", s.requireAuth(s.handleChatSessionsList))
	s.registerRouteOrDisable(mux, "/api/chat/branch", "webchat", s.requireAuth(s.handleChatBranch))
	s.registerRouteOrDisable(mux, "/api/chat/switch-thread", "webchat", s.requireAuth(s.handleChatSwitchThread))
	s.registerRouteOrDisable(mux, "/api/chat/rewind", "webchat", s.requireAuth(s.handleChatRewind))

	// User/auth management (session required)
	// Use the same middleware/context as the account-scoped chat endpoints so
	// cache ownership and persistence are always keyed by the same principal.
	mux.HandleFunc("/api/auth/me", s.requireAuth(s.handleMe))
	mux.HandleFunc("/api/auth/password", s.requireAuth(s.handleAuthPassword))
	mux.HandleFunc("/api/users", s.requireAuth(s.handleUsers))

	// Aggregate dashboard endpoint — all panels in one server round-trip
	mux.HandleFunc("/api/dashboard", s.requireAuth(s.handleDashboardAll))
	mux.HandleFunc("/api/audit", s.requireAuth(s.handleAudit))

	// Code-graph visualization (disabled in embedded profile).
	s.registerRouteOrDisable(mux, "/api/graph/hubs", "graph", s.requireAuth(s.handleGraphHubs))
	s.registerRouteOrDisable(mux, "/api/graph/surprising", "graph", s.requireAuth(s.handleGraphSurprising))
	s.registerRouteOrDisable(mux, "/api/graph/neighbors", "graph", s.requireAuth(s.handleGraphNeighbors))

	// Workflow visual composer (disabled in embedded profile).
	s.registerRouteOrDisable(mux, "/api/workflow/blocks", "workflows", s.requireAuth(s.handleWorkflowBlocks))
	s.registerRouteOrDisable(mux, "/api/workflow/blocks/", "workflows", s.requireAuth(s.handleWorkflowBlockItem))
	s.registerRouteOrDisable(mux, "/api/workflow/defs", "workflows", s.requireAuth(s.handleWorkflowDefs))
	s.registerRouteOrDisable(mux, "/api/workflow/defs/", "workflows", s.requireAuth(s.handleWorkflowDefs))
	s.registerRouteOrDisable(mux, "/api/workflow/triggers", "workflows", s.requireAuth(s.handleWorkflowTriggers))
	s.registerRouteOrDisable(mux, "/api/workflow/config", "workflows", s.requireAuth(s.handleWorkflowConfig))
	s.registerRouteOrDisable(mux, "/api/workflow/config/set", "workflows", s.requireAuth(s.handleWorkflowConfigSet))
	s.registerRouteOrDisable(mux, "/api/workflow/validate", "workflows", s.requireAuth(s.handleWorkflowValidate))
	s.registerRouteOrDisable(mux, "/api/workflow/save", "workflows", s.requireAuth(s.handleWorkflowSave))
	s.registerRouteOrDisable(mux, "/api/workflow/items", "workflows", s.requireAuth(s.handleWorkflowItems))
	s.registerRouteOrDisable(mux, "/api/workflow/items/", "workflows", s.requireAuth(s.handleWorkflowItems))
	s.registerRouteOrDisable(mux, "/api/dev/submit", "workflows", s.requireAuth(s.handleDevSubmit))
	s.registerRouteOrDisable(mux, "/api/proposal/draft", "workflows", s.requireAuth(s.handleProposalDraft))

	// Credential vault (WP-C.2c): the user re-presents their login password to
	// unlock; the root-owned UDS peer plus X-Aimee-Webuser lets aimee-server
	// resolve this user's webuser: vault without a shared bearer.
	mux.HandleFunc("/api/vault/unlock", s.requireAuth(s.handleVaultUnlock))
	mux.HandleFunc("/api/vault/password", s.requireAuth(s.handleVaultPassword))
	mux.HandleFunc("/api/vault/credentials", s.requireAuth(s.handleVaultCredentials))

	// Git projects (disabled in embedded profile).
	mux.HandleFunc("/api/ready", s.requireAuth(s.handleReady))
	s.registerRouteOrDisable(mux, "/api/git/projects", "projects", s.requireAuth(s.handleGitProjects))
	s.registerRouteOrDisable(mux, "/api/git/projects/delete", "projects", s.requireAuth(s.handleGitProjectDelete))
	s.registerRouteOrDisable(mux, "/api/git/clone", "projects", s.requireAuth(s.handleGitClone))
	s.registerRouteOrDisable(mux, "/api/git/org-repos", "projects", s.requireAuth(s.handleGitOrgRepos))
	s.registerRouteOrDisable(mux, "/api/git/clone-org", "projects", s.requireAuth(s.handleGitCloneOrg))
	s.registerRouteOrDisable(mux, "/api/git/op", "projects", s.requireAuth(s.handleGitOp))
	s.registerRouteOrDisable(mux, "/api/git/session-dir", "projects", s.requireAuth(s.handleGitSessionDir))
	s.registerRouteOrDisable(mux, "/api/git/credentials", "projects", s.requireAuth(s.handleGitCredentials))
	s.registerRouteOrDisable(mux, "/api/git/sshkey", "projects", s.requireAuth(s.handleGitSSHKey))
	s.registerRouteOrDisable(mux, "/api/git/oauth/github/start", "projects", s.requireAuth(s.handleGitOauthGithubStart))
	s.registerRouteOrDisable(mux, "/api/git/oauth/github/poll", "projects", s.requireAuth(s.handleGitOauthGithubPoll))
	s.registerRouteOrDisable(mux, "/api/git/oauth/github/config", "projects", s.requireAuth(s.handleGitOauthGithubConfig))
	s.registerRouteOrDisable(mux, "/api/git/oauth/github/web/start", "projects", s.requireAuth(s.handleGitOauthGithubWebStart))
	s.registerRouteOrDisable(mux, "/api/git/oauth/github/callback", "projects", s.handleGitOauthGithubCallback)
	s.registerRouteOrDisable(mux, "/api/git/oauth/github/web/callback", "projects", s.requireAuth(s.handleGitOauthGithubWebCallback))
	s.registerRouteOrDisable(mux, "/api/git/oauth/device/start", "projects", s.requireAuth(s.handleGitOauthDeviceStart))
	s.registerRouteOrDisable(mux, "/api/git/oauth/device/poll", "projects", s.requireAuth(s.handleGitOauthDevicePoll))
	s.registerRouteOrDisable(mux, "/api/git/oauth/device/config", "projects", s.requireAuth(s.handleGitOauthDeviceConfig))

	// Server-orchestrated container deploy (disabled in embedded profile).
	mux.HandleFunc("/api/clients", s.requireAuth(s.handleClients))
	mux.HandleFunc("/api/clients/revoke", s.requireAuth(s.handleClients))
	s.registerRouteOrDisable(mux, "/api/deploy/apply", "container_deploy", s.requireAuth(s.handleDeployApply))
	s.registerRouteOrDisable(mux, "/api/deploy/status", "container_deploy", s.requireAuth(s.handleDeployStatus))
	mux.HandleFunc("/api/setup/appliance", s.requireAuth(s.handleSetupAppliance))
	// The wizard's embedder picker. Without this the topology step offers no bundled
	// model and a new user cannot complete setup in the browser.
	mux.HandleFunc("/api/embedders", s.requireAuth(s.handleEmbedders))
	// The wizard's embedder picker. Without this the topology step offers no bundled
	// model and a new user cannot complete setup in the browser.
	// The wizard's embedder picker. Without this the topology step offers no bundled
	// model and a new user cannot complete setup in the browser.
	mux.HandleFunc("/api/auth/mode", s.handleAuthMode)
	mux.HandleFunc("/api/setup/account", s.requireAuth(s.handleSetupAccount))

	// Live endpoints backed by aimee-server socket
	mux.HandleFunc("/api/hosts", s.requireAuth(s.handleHosts))
	// The model roster. A roster entry is one (endpoint, model) runtime target,
	// so the tab and these routes are "models"; "/api/agents" is the pre-rename
	// spelling, still served so an older GUI build keeps working.
	s.registerModelRoutes(mux, "/api/models")
	s.registerModelRoutes(mux, "/api/agents")
	// Saved provider connections are independent of their model roster.
	mux.HandleFunc("GET /api/providers", s.requireAuth(s.handleProviderConnections))
	mux.HandleFunc("POST /api/providers/save", s.requireAuth(s.handleProviderSaveConnection))
	mux.HandleFunc("POST /api/providers/remove", s.requireAuth(s.handleProviderRemoveConnection))
	mux.HandleFunc("GET /api/providers/catalog", s.requireAuth(s.handleProviderList))
	mux.HandleFunc("POST /api/providers/models", s.requireAuth(s.handleProviderConnectionModels))
	// Role registry (the shared vocabulary matched between personas and agents).
	mux.HandleFunc("/api/roles", s.requireAuth(s.handleRoles))
	mux.HandleFunc("/api/roles/", s.requireAuth(s.handleRoleItem))
	// Named roundtable presets (disabled in embedded profile).
	s.registerRouteOrDisable(mux, "/api/roundtables", "roundtable", s.requireAuth(s.handleRoundtables))
	s.registerRouteOrDisable(mux, "/api/roundtables/", "roundtable", s.requireAuth(s.handleRoundtableItem))
	mux.HandleFunc("/api/rules", s.requireAuth(s.handleCollabRulesList))
	mux.HandleFunc("/api/rules/active", s.requireAuth(s.handleCollabRulesActive))
	mux.HandleFunc("POST /api/rules/{id}/{action}", s.requireAuth(s.handleCollabRuleAction))
	mux.HandleFunc("/api/delegations", s.requireAuth(s.handleDelegations))
	mux.HandleFunc("/api/metrics", s.requireAuth(s.handleMetrics))
	mux.HandleFunc("GET /api/sessions/workflows/channel/{channel}", s.requireAuth(s.handleWorkflowByChannel))
	mux.HandleFunc("POST /api/sessions/workflows/{id}/pause", s.requireAuth(s.handleWorkflowPause))

	// Live endpoints backed by aimee-server socket (extended dashboard)
	mux.HandleFunc("/api/traces", s.requireAuth(s.dataArrayHandler("dashboard.traces")))
	mux.HandleFunc("/api/plans", s.requireAuth(s.dataArrayHandler("dashboard.plans")))
	mux.HandleFunc("/api/logs", s.requireAuth(s.dataArrayHandler("dashboard.logs")))
	mux.HandleFunc("GET /api/plugins", s.requireAuth(s.handlePluginsList))
	mux.HandleFunc("POST /api/plugins/{name}/toggle", s.requireAuth(s.handlePluginToggle))
	mux.HandleFunc("/api/memory-stats", s.requireAuth(s.dataObjectHandler("dashboard.memory_stats")))
	mux.HandleFunc("/api/dashboard/onboard", s.requireAuth(s.dataObjectHandler("dashboard.onboard")))
	mux.HandleFunc("/api/dashboard/plugins", s.requireAuth(s.dataObjectHandler("dashboard.plugins")))
	// Channels (stored in local SQLite)
	mux.HandleFunc("GET /api/channels", s.requireAuth(s.handleChannelsList))
	mux.HandleFunc("POST /api/channels", s.requireAuth(s.handleChannelsCreate))
	mux.HandleFunc("GET /api/channels/{name}/messages", s.requireAuth(s.handleChannelMessages))
	mux.HandleFunc("POST /api/channels/{name}/messages", s.requireAuth(s.handleChannelPost))
	mux.HandleFunc("GET /api/channels/{name}/events", s.requireAuth(s.handleChannelEvents))
	// LSP diagnostics (live from aimee-server)
	mux.HandleFunc("/api/lsp/diagnostics/summary", s.requireAuth(s.handleLSPDiagnosticsSummary))
}

func (s *server) embeddedDisabledHandler(feature string) http.HandlerFunc {
	return func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "application/json")
		w.WriteHeader(http.StatusForbidden)
		_ = json.NewEncoder(w).Encode(map[string]any{
			"error":   "feature disabled in embedded deployment profile",
			"feature": feature,
			"profile": s.cfg.profile,
		})
	}
}

func (s *server) registerRouteOrDisable(mux *http.ServeMux, pattern, feature string, handler http.HandlerFunc) {
	if s.cfg.isEmbedded() {
		mux.HandleFunc(pattern, s.embeddedDisabledHandler(feature))
		return
	}
	mux.HandleFunc(pattern, handler)
}

func (s *server) handleDeploymentProfile(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodGet {
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}
	disabled := []string{}
	if s.cfg.isEmbedded() {
		disabled = append(disabled, embeddedDisabledFeatures...)
	}
	upstreamMode := "standalone"
	if s.cfg.upstreamURL != "" {
		upstreamMode = "full_fat"
	}
	w.Header().Set("Content-Type", "application/json")
	_ = json.NewEncoder(w).Encode(map[string]any{
		"profile":           s.cfg.profile,
		"embedded":          s.cfg.isEmbedded(),
		"base_path":         s.cfg.basePath,
		"landing_path":      s.cfg.landingPath(),
		"disabled_features": disabled,
		"upstream_mode":     upstreamMode,
		"upstream_url":      s.cfg.upstreamURL,
		"auth_mode":         s.effectiveAuthMode(r.Context()),
		"trusted_proxy":     s.trustedProxy != nil,
	})
}

func (s *server) handleRoot(w http.ResponseWriter, r *http.Request) {
	if r.URL.Path != "/" {
		http.NotFound(w, r)
		return
	}
	http.Redirect(w, r, s.cfg.landingPath(), http.StatusFound)
}

func (s *server) handleStubArray(w http.ResponseWriter, r *http.Request) {
	w.Header().Set("Content-Type", "application/json")
	fmt.Fprintf(w, "[]")
}

func (s *server) handleStubObject(w http.ResponseWriter, r *http.Request) {
	w.Header().Set("Content-Type", "application/json")
	fmt.Fprintf(w, "{}")
}

func (s *server) handleLSPStub(w http.ResponseWriter, r *http.Request) {
	w.Header().Set("Content-Type", "application/json")
	fmt.Fprintf(w, `{"errors":0,"warnings":0,"active_servers":0}`)
}

func openDB(dbPath string) (*sql.DB, error) {
	if err := os.MkdirAll(filepath.Dir(dbPath), 0o700); err != nil {
		return nil, err
	}

	db, err := sql.Open("sqlite3", dbPath+"?_journal=WAL&_busy_timeout=5000")
	if err != nil {
		return nil, err
	}

	for _, m := range auth.Migrations {
		if _, err := db.Exec(m); err != nil {
			return nil, fmt.Errorf("migrate: %w", err)
		}
	}

	return db, nil
}

func ensureTLSCertificate(cfg *config, vault webchatVaultStore) (tls.Certificate, error) {
	if cfg.keyFile != "" {
		return tls.Certificate{}, errors.New("TLS private-key files are unsupported; import the key into Vault")
	}
	certPath := cfg.certFile
	if certPath == "" {
		certPath = filepath.Join(filepath.Dir(cfg.dbPath), "webchat.crt")
	}

	snap, err := vault.Snapshot()
	if err != nil {
		return tls.Certificate{}, err
	}
	keyPEM := []byte(snap.TLSKey)
	if len(keyPEM) == 0 {
		priv, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
		if err != nil {
			return tls.Certificate{}, err
		}
		der, err := x509.MarshalECPrivateKey(priv)
		if err != nil {
			return tls.Certificate{}, err
		}
		keyPEM = pem.EncodeToMemory(&pem.Block{Type: "EC PRIVATE KEY", Bytes: der})
		if err := vault.Seal("tls_key", keyPEM); err != nil {
			wipeBytes(keyPEM)
			return tls.Certificate{}, err
		}
	}
	defer wipeBytes(keyPEM)
	signer, err := parseTLSPrivateKey(keyPEM)
	if err != nil {
		return tls.Certificate{}, err
	}

	certPEM, readErr := os.ReadFile(certPath)
	if readErr == nil {
		if pair, err := tls.X509KeyPair(certPEM, keyPEM); err == nil && certificateCoversCurrentSANs(certPEM) {
			return pair, nil
		}
	}
	certPEM, err = generateSelfSignedCert(signer)
	if err != nil {
		return tls.Certificate{}, err
	}
	if err := os.MkdirAll(filepath.Dir(certPath), 0o700); err != nil {
		return tls.Certificate{}, err
	}
	if err := os.WriteFile(certPath, certPEM, 0o644); err != nil {
		return tls.Certificate{}, err
	}
	return tls.X509KeyPair(certPEM, keyPEM)
}

// certificateCoversCurrentSANs detects certificates minted by older runtime-web
// builds (typically DNS:localhost only). The private key remains sealed in Vault;
// only the public self-signed certificate is regenerated when the address set no
// longer covers how this instance can be reached.
func certificateCoversCurrentSANs(certPEM []byte) bool {
	block, _ := pem.Decode(certPEM)
	if block == nil || block.Type != "CERTIFICATE" {
		return false
	}
	cert, err := x509.ParseCertificate(block.Bytes)
	if err != nil || time.Now().Before(cert.NotBefore) || time.Now().After(cert.NotAfter) {
		return false
	}
	dnsNames, ipAddrs := requiredCertSANs()
	for _, name := range dnsNames {
		if cert.VerifyHostname(name) != nil {
			return false
		}
	}
	for _, ip := range ipAddrs {
		if cert.VerifyHostname(ip.String()) != nil {
			return false
		}
	}
	return true
}

func wipeBytes(value []byte) {
	for i := range value {
		value[i] = 0
	}
}

func parseTLSPrivateKey(keyPEM []byte) (crypto.Signer, error) {
	block, _ := pem.Decode(keyPEM)
	if block == nil {
		return nil, errors.New("invalid Vault TLS private key")
	}
	if key, err := x509.ParseECPrivateKey(block.Bytes); err == nil {
		return key, nil
	}
	if key, err := x509.ParsePKCS8PrivateKey(block.Bytes); err == nil {
		if signer, ok := key.(crypto.Signer); ok {
			return signer, nil
		}
	}
	if key, err := x509.ParsePKCS1PrivateKey(block.Bytes); err == nil {
		return key, nil
	}
	return nil, errors.New("unsupported Vault TLS private key")
}

// certSANs builds the Subject Alternative Names for the auto-generated cert so
// it can actually be trusted for how the browser reaches webchat. A cert with
// only DNS:localhost cannot validate for https://<LAN-IP>:8443, which (besides
// the usual warning) makes browsers refuse to register VSCode's service worker
// ("An SSL certificate error occurred when fetching the script") so the editor's
// webviews break. Newly issued certificates retain automatic hostname and
// interface coverage alongside the declared deployment SANs. Certificate reuse
// requires only stable declared identities when configured, so a changing
// container address cannot invalidate an already trusted certificate.
// AIMEE_TLS_EXTRA_SAN is the public deployment setting and
// accepts the same comma/space-separated DNS:/IP: syntax as the native server.
func certSANs() (dnsNames []string, ipAddrs []net.IP) {
	return certSANsWithDiscovery(true)
}

func requiredCertSANs() (dnsNames []string, ipAddrs []net.IP) {
	return certSANsWithDiscovery(false)
}

func certSANsWithDiscovery(includeDiscovered bool) (dnsNames []string, ipAddrs []net.IP) {
	dnsSeen := map[string]bool{}
	ipSeen := map[string]bool{}
	addDNS := func(n string) {
		n = strings.TrimSpace(n)
		if n != "" && !dnsSeen[n] {
			dnsSeen[n] = true
			dnsNames = append(dnsNames, n)
		}
	}
	addIP := func(ip net.IP) {
		if ip != nil && !ipSeen[ip.String()] {
			ipSeen[ip.String()] = true
			ipAddrs = append(ipAddrs, ip)
		}
	}

	addDNS("localhost")
	addIP(net.ParseIP("127.0.0.1"))
	addIP(net.ParseIP("::1"))
	// Operator overrides for names/IPs not derivable here (e.g. a reverse-proxy
	// hostname). Keep the webchat-specific variable for compatibility, but honor
	// the shared deployment setting used by Compose and SmoothNAS first.
	configured := false
	for _, envName := range []string{"AIMEE_TLS_EXTRA_SAN", "AIMEE_WEBCHAT_TLS_SANS"} {
		for _, s := range strings.FieldsFunc(os.Getenv(envName), func(r rune) bool {
			return r == ',' || r == ' ' || r == '\t' || r == '\n' || r == '\r'
		}) {
			s = strings.TrimSpace(s)
			if len(s) >= 4 && strings.EqualFold(s[:4], "DNS:") {
				s = s[4:]
			} else if len(s) >= 3 && strings.EqualFold(s[:3], "IP:") {
				s = s[3:]
			}
			if s == "" {
				continue
			}
			configured = true
			if ip := net.ParseIP(s); ip != nil {
				addIP(ip)
			} else {
				addDNS(s)
			}
		}
	}
	// Preserve automatic coverage when minting a cert. During reuse, declared
	// stable identities suffice; without declarations retain legacy discovery.
	if includeDiscovered || !configured {
		if h, err := os.Hostname(); err == nil {
			addDNS(h)
		}
		if addrs, err := net.InterfaceAddrs(); err == nil {
			for _, a := range addrs {
				if ipnet, ok := a.(*net.IPNet); ok && !ipnet.IP.IsLoopback() {
					addIP(ipnet.IP)
				}
			}
		}
	}
	return dnsNames, ipAddrs
}

func generateSelfSignedCert(priv crypto.Signer) ([]byte, error) {
	dnsNames, ipAddrs := certSANs()

	serial, _ := rand.Int(rand.Reader, new(big.Int).Lsh(big.NewInt(1), 128))
	tmpl := &x509.Certificate{
		SerialNumber:          serial,
		Subject:               pkix.Name{CommonName: "aimee-runtime-web"},
		NotBefore:             time.Now().Add(-time.Minute),
		NotAfter:              time.Now().Add(10 * 365 * 24 * time.Hour),
		KeyUsage:              x509.KeyUsageDigitalSignature | x509.KeyUsageCertSign,
		ExtKeyUsage:           []x509.ExtKeyUsage{x509.ExtKeyUsageServerAuth},
		BasicConstraintsValid: true,
		IsCA:                  true,
		DNSNames:              dnsNames,
		IPAddresses:           ipAddrs,
	}

	certDER, err := x509.CreateCertificate(rand.Reader, tmpl, tmpl, priv.Public(), priv)
	if err != nil {
		return nil, err
	}
	return pem.EncodeToMemory(&pem.Block{Type: "CERTIFICATE", Bytes: certDER}), nil
}
