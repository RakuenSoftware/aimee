package main

import (
	"flag"
	"fmt"
	"log"
	"os"
	"strings"

	"github.com/RakuenSoftware/smoothgui/auth"
)

func main() {
	// PAMAuthenticate runs the credential check in a subprocess so a PAM abort or
	// hang cannot take down the long-lived HTTP server — and that subprocess is
	// THIS binary re-executed with __pam_auth. Without this dispatch the helper
	// falls through to the flag parser and every login fails, so the check has to
	// come before anything else touches os.Args.
	if len(os.Args) > 1 && os.Args[1] == "__pam_auth" {
		os.Exit(auth.RunPAMHelper(os.Args[2:]))
	}

	port := flag.Int("port", 8443, "HTTPS listen port (use 8080 for plain HTTP)")
	bindAddr := flag.String("bind", "", "Optional explicit listen address (e.g. 127.0.0.1:8443; env AIMEE_WEB_BIND)")
	noTLS := flag.Bool("no-tls", false, "Serve plain HTTP (for loopback reverse-proxy termination; env AIMEE_WEB_NO_TLS)")
	profile := flag.String("profile", "", "Deployment profile: full or embedded (env AIMEE_DEPLOYMENT_PROFILE)")
	basePath := flag.String("base-path", "", "Optional reverse-proxy base path (e.g. /aimee-app; env AIMEE_WEB_BASE_PATH)")
	upstreamURL := flag.String("upstream-url", "", "Optional parent full-fat Aimee URL for embedded mode (env AIMEE_UPSTREAM_URL)")
	upstreamProfileDir := flag.String("upstream-profile-dir", "", "Optional enrolled mTLS client profile dir for upstream proxying in embedded mode (env AIMEE_UPSTREAM_PROFILE_DIR)")
	trustedProxySecretFile := flag.String("trusted-proxy-secret-file", "", "Optional 0600/0640 shared secret file for loopback reverse-proxy user forwarding (env AIMEE_WEB_TRUSTED_PROXY_SECRET_FILE)")
	trustedProxyUserHeader := flag.String("trusted-proxy-user-header", "", "Header carrying host-authenticated username when trusted proxy auth is enabled (env AIMEE_WEB_TRUSTED_PROXY_USER_HEADER)")
	certFile := flag.String("cert", "", "TLS certificate file (PEM); auto-generated if empty")
	keyFile := flag.String("key", "", "TLS key file (PEM); auto-generated if empty")
	socketPath := flag.String("socket", "", "aimee-server Unix socket path (default: ~/.config/aimee/aimee.sock)")
	dbPath := flag.String("db", "", "Session database path (default: ~/.config/aimee/webchat.db)")
	spaPath := flag.String("spa", "", "Path to built frontend SPA HTML (auto-discovered by profile if empty)")
	requireOriginalInput := flag.Bool("require-original-input", false, "Require the native original-input contract before chat admission")
	flag.Parse()

	cfg, err := newConfig(*port, *certFile, *keyFile, *socketPath, *dbPath, *spaPath)
	if err != nil {
		fmt.Fprintf(os.Stderr, "aimee-runtime-web: config: %v\n", err)
		os.Exit(1)
	}
	if *bindAddr != "" {
		cfg.bindAddr = *bindAddr
	}
	if *noTLS {
		cfg.noTLS = true
	}
	if *profile != "" {
		cfg.profile = normalizeDeploymentProfile(*profile)
	}
	if *basePath != "" {
		cfg.basePath = normalizeBasePath(*basePath)
	}
	if *upstreamURL != "" {
		cfg.upstreamURL = *upstreamURL
	}
	if *upstreamProfileDir != "" {
		cfg.upstreamProfileDir = *upstreamProfileDir
	}
	if *trustedProxySecretFile != "" {
		cfg.trustedProxySecretFile = *trustedProxySecretFile
	}
	if *trustedProxyUserHeader != "" {
		cfg.trustedProxyUserHeader = *trustedProxyUserHeader
	}

	cfg.requireOriginalInput = *requireOriginalInput

	upstreamReady := cfg.isEmbedded() && strings.HasPrefix(cfg.upstreamURL, "https://") && enrolledProfileReady(cfg.upstreamProfileDir)
	if cfg.isEmbedded() && cfg.upstreamURL != "" && !upstreamReady {
		log.Printf("aimee-runtime-web: warning: AIMEE_UPSTREAM_URL=%q configured without a ready mTLS profile in AIMEE_UPSTREAM_PROFILE_DIR=%q; /v1 proxy will use local UDS", cfg.upstreamURL, cfg.upstreamProfileDir)
	}
	log.Printf("aimee-runtime-web: starting on %s (profile=%s base_path=%q tls=%v trusted_proxy=%v upstream_proxied=%v)", cfg.listenAddr(), cfg.profile, cfg.basePath, cfg.tlsEnabled(), cfg.trustedProxySecretFile != "", upstreamReady)
	if err := run(cfg); err != nil {
		fmt.Fprintf(os.Stderr, "aimee-runtime-web: %v\n", err)
		os.Exit(1)
	}
}
