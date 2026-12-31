package main

import (
	"fmt"
	"net"
	"os"
	"path/filepath"
	"strings"
)

type config struct {
	requireOriginalInput   bool
	port                   int
	bindAddr               string
	noTLS                  bool
	profile                string
	basePath               string
	upstreamURL            string
	upstreamProfileDir     string
	trustedProxySecretFile string
	trustedProxyUserHeader string
	trustedProxyAdminUser  string
	certFile               string
	keyFile              string
	socketPath             string
	dbPath                 string
	spaPath              string
	// PAM service backing dashboard logins (/etc/pam.d/<name>). Overridable so a
	// deployment can point at its own stack rather than the shipped default.
	pamService string
}

// webchatLoginGroup scopes the accounts the dashboard may see, create or remove,
// so a container system user is never a dashboard login by accident.
const webchatLoginGroup = "aimee-webchat"

const defaultWebchatPAMService = "aimee"

const (
	deploymentProfileFull     = "full"
	deploymentProfileEmbedded = "embedded"
)

// embeddedDisabledFeatures lists the full-fat Aimee capabilities refused when
// aimee-runtime-web runs with --profile embedded (e.g. inside SmoothLLM).
var embeddedDisabledFeatures = []string{
	"webchat",
	"editor",
	"workflows",
	"roundtable",
	"graph",
	"projects",
	"container_deploy",
}

func normalizeDeploymentProfile(raw string) string {
	switch strings.ToLower(strings.TrimSpace(raw)) {
	case deploymentProfileEmbedded:
		return deploymentProfileEmbedded
	default:
		return deploymentProfileFull
	}
}

func normalizeBasePath(raw string) string {
	p := strings.TrimSpace(raw)
	if p == "" || p == "/" {
		return ""
	}
	if !strings.HasPrefix(p, "/") {
		p = "/" + p
	}
	return strings.TrimRight(p, "/")
}

func (c *config) isEmbedded() bool {
	return c != nil && c.profile == deploymentProfileEmbedded
}

func (c *config) withBasePath(path string) string {
	if !strings.HasPrefix(path, "/") {
		path = "/" + path
	}
	if c == nil || c.basePath == "" {
		return path
	}
	return c.basePath + path
}

func (c *config) landingPath() string {
	if c.isEmbedded() {
		return c.withBasePath("/dashboard")
	}
	return c.withBasePath("/chat")
}

func (c *config) cookiePath() string {
	if c != nil && c.basePath != "" {
		return c.basePath
	}
	return "/"
}

func newConfig(port int, certFile, keyFile, socketPath, dbPath, spaPath string) (*config, error) {
	home, err := os.UserHomeDir()
	if err != nil {
		return nil, fmt.Errorf("home dir: %w", err)
	}
	aimeeDir := filepath.Join(home, ".config", "aimee")

	if socketPath == "" {
		socketPath = filepath.Join(aimeeDir, "aimee.sock")
	}
	if dbPath == "" {
		dbPath = filepath.Join(aimeeDir, "webchat.db")
	}

	noTLSRaw := strings.ToLower(strings.TrimSpace(os.Getenv("AIMEE_WEB_NO_TLS")))
	noTLS := noTLSRaw == "1" || noTLSRaw == "true" || noTLSRaw == "yes" || noTLSRaw == "on"

	trustedProxyUserHeader := strings.TrimSpace(os.Getenv("AIMEE_WEB_TRUSTED_PROXY_USER_HEADER"))
	if trustedProxyUserHeader == "" {
		trustedProxyUserHeader = defaultTrustedProxyUserHeader
	}
	trustedProxyAdminUser := strings.TrimSpace(os.Getenv("AIMEE_WEB_TRUSTED_PROXY_ADMIN_USER"))
	if trustedProxyAdminUser == "" {
		trustedProxyAdminUser = "admin"
	}

	return &config{
		port:                   port,
		bindAddr:               strings.TrimSpace(os.Getenv("AIMEE_WEB_BIND")),
		noTLS:                  noTLS,
		profile:                normalizeDeploymentProfile(os.Getenv("AIMEE_DEPLOYMENT_PROFILE")),
		basePath:               normalizeBasePath(os.Getenv("AIMEE_WEB_BASE_PATH")),
		upstreamURL:            strings.TrimSpace(os.Getenv("AIMEE_UPSTREAM_URL")),
		upstreamProfileDir:     strings.TrimSpace(os.Getenv("AIMEE_UPSTREAM_PROFILE_DIR")),
		trustedProxySecretFile: strings.TrimSpace(os.Getenv("AIMEE_WEB_TRUSTED_PROXY_SECRET_FILE")),
		trustedProxyUserHeader: trustedProxyUserHeader,
		trustedProxyAdminUser:  trustedProxyAdminUser,
		certFile:               certFile,
		keyFile:                keyFile,
		socketPath:             socketPath,
		dbPath:                 dbPath,
		spaPath:                spaPath,
		pamService:             pamServiceFromEnv(),
	}, nil
}

func (c *config) listenAddr() string {
	if c.bindAddr != "" {
		return c.bindAddr
	}
	return fmt.Sprintf(":%d", c.port)
}

func (c *config) tlsEnabled() bool {
	if c.noTLS {
		return false
	}
	return c.port != 8080 && c.port != 80
}

// isLoopbackListenAddr returns true only when addr explicitly binds a loopback
// interface (127.0.0.0/8, ::1, or localhost). Wildcard binds like ":8444" or
// "0.0.0.0:8444" return false so AIMEE_WEB_NO_TLS=1 cannot expose cleartext
// HTTP on non-loopback interfaces.
func isLoopbackListenAddr(addr string) bool {
	host, _, err := net.SplitHostPort(strings.TrimSpace(addr))
	if err != nil {
		return false
	}
	host = strings.Trim(strings.TrimSpace(host), "[]")
	if host == "" {
		return false
	}
	if strings.EqualFold(host, "localhost") {
		return true
	}
	ip := net.ParseIP(host)
	return ip != nil && ip.IsLoopback()
}

// pamServiceFromEnv resolves the PAM service backing dashboard logins.
func pamServiceFromEnv() string {
	if name := strings.TrimSpace(os.Getenv("AIMEE_WEBCHAT_PAM_SERVICE")); name != "" {
		return name
	}
	return defaultWebchatPAMService
}
