package main

// vscode.go: the /vscode reverse-proxy (webchat-git WP-J). The browser opens an
// in-app VSCode (code-server) running on aimee-server. aimee-server owns the
// editor process (WP-I) — it has the workspace files and the sealed-vault git
// env — and exposes it on a per-webuser loopback port via POST /v1/workspace/
// editor. webchat ensures that editor exists, then reverse-proxies /vscode/* to
// 127.0.0.1:<port> (HTTP + WebSocket). The loopback port never reaches the
// browser; the user only ever talks to webchat's own origin (so the iframe is
// same-origin and code-server's git credentials stay server-side, vault-only).
//
// Deployment note: this assumes webchat and aimee-server share a network
// namespace (the aimee-server image), so 127.0.0.1:<port> is reachable. The
// editor feature is scoped to that image by design.

import (
	"context"
	"encoding/json"
	"errors"
	"net"
	"net/http"
	"net/http/httputil"
	"net/url"
	"strconv"
	"strings"
	"sync"
	"time"
)

// editorPortTTL bounds how long a resolved per-user editor port is reused before
// re-confirming with aimee-server (which also keeps the editor's idle timer warm).
const editorPortTTL = 30 * time.Second

type editorPortEntry struct {
	port   int
	expiry time.Time
}

// editorPorts caches the one environment editor port so we do not call ensure on every
// asset/WebSocket request. On a dial failure the entry is dropped and re-ensured.
var editorPorts sync.Map

const editorEnvironmentKey = "environment"

// ensureEditorPort asks aimee-server to (idempotently) start the user's editor
// and returns its loopback port. Cached for editorPortTTL. force bypasses the
// cache (used after a dial failure, in case the editor was reaped/respawned).
func (s *server) ensureEditorPort(ctx context.Context, username string, force bool) (int, int, error) {
	if !force {
		if v, ok := editorPorts.Load(editorEnvironmentKey); ok {
			e := v.(editorPortEntry)
			if time.Now().Before(e.expiry) {
				return e.port, http.StatusOK, nil
			}
		}
	}
	st, data, err := s.v1RequestWebuser(ctx, username, http.MethodPost, "/v1/workspace/editor", []byte(`{}`))
	if err != nil {
		return 0, http.StatusServiceUnavailable, err
	}
	if st != http.StatusOK {
		editorPorts.Delete(editorEnvironmentKey)
		return 0, st, nil
	}
	var up struct {
		OK   bool `json:"ok"`
		Port int  `json:"port"`
	}
	if json.Unmarshal(data, &up) != nil || up.Port <= 0 {
		return 0, http.StatusBadGateway, nil
	}
	editorPorts.Store(editorEnvironmentKey, editorPortEntry{port: up.Port, expiry: time.Now().Add(editorPortTTL)})
	return up.Port, http.StatusOK, nil
}

// handleVSCode reverse-proxies /vscode/* to the calling user's code-server. The
// /vscode mount prefix is stripped before forwarding. code-server derives
// relative asset URLs from the upstream path, as required by its documented
// path-rewriting proxy deployment. The webchat session cookie and bearer are
// stripped so code-server never sees webchat's auth material.
func (s *server) handleVSCode(w http.ResponseWriter, r *http.Request) {
	username := currentUser(r)
	if username == "" {
		http.Error(w, "authentication required", http.StatusUnauthorized)
		return
	}

	// requireAuth gates this route on the session cookie, but a cookie alone is
	// CSRF-able: a cross-origin page in the victim's browser can open
	// ws://<webchat>/vscode/... (or POST to code-server's HTTP API) carrying the
	// victim's cookie and drive the integrated terminal. Cookie SameSite=Strict
	// helps but is not an explicit gate, so reject any cross-origin request here.
	// The editor's own assets/XHR/WebSocket all originate from our same-origin
	// iframe, so legitimate traffic always matches; only foreign origins are cut.
	if !sameOriginRequest(r) {
		http.Error(w, "cross-origin request rejected", http.StatusForbidden)
		return
	}

	// Bare /vscode must become /vscode/ at OUR origin — otherwise code-server
	// would answer the slash-less path with a redirect to /vscode/ built from the
	// upstream Host, leaking the loopback port and bouncing the browser off our
	// origin. Redirecting here keeps everything same-origin.
	if r.URL.Path == "/vscode" {
		destination := "/vscode/"
		if r.URL.RawQuery != "" {
			destination += "?" + r.URL.RawQuery
		}
		http.Redirect(w, r, destination, http.StatusMovedPermanently)
		return
	}

	// A bounded context just for the ensure RPC (the proxied stream itself uses
	// the request context, which may be long-lived for WebSocket sessions).
	ectx, cancel := context.WithTimeout(r.Context(), socketCallTimeout)
	port, st, err := s.ensureEditorPort(ectx, username, false)
	cancel()
	if err != nil {
		http.Error(w, "editor unavailable", http.StatusServiceUnavailable)
		return
	}
	if st == http.StatusServiceUnavailable || st == 503 {
		http.Error(w, "editor not enabled", http.StatusServiceUnavailable)
		return
	}
	if port <= 0 {
		http.Error(w, "editor unavailable", http.StatusBadGateway)
		return
	}

	s.proxyToEditor(w, r, username, port)
}

// editorProxyTransport is shared across all /vscode/* proxy requests so
// loopback connections are pooled cleanly instead of leaking a fresh
// http.Transport (and idle keep-alive goroutines) per HTTP request.
var editorProxyTransport = &http.Transport{
	DialContext: func(ctx context.Context, network, addr string) (net.Conn, error) {
		host, _, err := net.SplitHostPort(addr)
		if err != nil || host != "127.0.0.1" {
			return nil, errors.New("editor proxy: non-loopback target refused")
		}
		return (&net.Dialer{Timeout: 5 * time.Second}).DialContext(ctx, network, addr)
	},
	MaxIdleConns:        64,
	MaxIdleConnsPerHost: 16,
	IdleConnTimeout:     60 * time.Second,
}

// proxyToEditor forwards the request to 127.0.0.1:<port>. httputil.ReverseProxy
// transparently handles WebSocket upgrades (the "Connection: Upgrade" tunnel
// code-server uses for the terminal + editor sync).
func (s *server) proxyToEditor(w http.ResponseWriter, r *http.Request, username string, port int) {
	target := &url.URL{Scheme: "http", Host: "127.0.0.1:" + strconv.Itoa(port)}
	origHost := r.Host
	proxy := &httputil.ReverseProxy{
		Transport: editorProxyTransport,
		Director: func(req *http.Request) {
			req.URL.Scheme = target.Scheme
			req.URL.Host = target.Host
			stripEditorMount(req.URL)
			// Preserve the externally-visible host/proto via X-Forwarded-* so
			// code-server builds correct absolute URLs (asset/WebSocket) for the
			// proxied sub-path, then point the upstream Host at the loopback peer.
			req.Header.Set("X-Forwarded-Host", origHost)
			req.Header.Set("X-Forwarded-Proto", forwardedProto(r))
			if ip, _, e := net.SplitHostPort(r.RemoteAddr); e == nil {
				req.Header.Set("X-Forwarded-For", ip)
			}
			req.Host = target.Host
			// code-server runs with --auth none behind our auth gate; it must not
			// receive webchat's session cookie or bearer.
			req.Header.Del("Cookie")
			req.Header.Del("Authorization")
		},
		ModifyResponse: func(resp *http.Response) error {
			// The editor is embedded in a same-origin iframe; force SAMEORIGIN so
			// it frames regardless of what code-server emits, while still blocking
			// cross-origin clickjacking of the proxy.
			resp.Header.Set("X-Frame-Options", "SAMEORIGIN")
			// Upstream root paths belong to the editor mount, including
			// redirects back to its loopback peer. Relative and external URLs
			// retain their original meaning and are never laundered to ours.
			if loc := resp.Header.Get("Location"); loc != "" {
				if u, e := url.Parse(loc); e == nil {
					local := u.Host == "" && u.Scheme == ""
					loopback := u.Host == target.Host && (u.Scheme == "" || u.Scheme == "http" || u.Scheme == "https")
					if loopback && u.Path == "" {
						u.Path = "/"
					}
					if (local || loopback) && strings.HasPrefix(u.Path, "/") {
						if u.User != nil || !prefixEditorMount(u) {
							return errors.New("invalid editor redirect")
						}
						u.Scheme, u.Host = "", ""
						resp.Header.Set("Location", u.String())
					}
				}
			}
			// A worker served through this proxy must not control the parent
			// application. Translate an upstream root scope to our mount; an
			// invalid scope falls back to the browser's narrower script path.
			if allowed := resp.Header.Get("Service-Worker-Allowed"); allowed != "" {
				u, e := url.Parse(allowed)
				if e == nil && u.Scheme == "" && u.Host == "" && u.User == nil && u.RawQuery == "" && u.Fragment == "" && prefixEditorMount(u) {
					resp.Header.Set("Service-Worker-Allowed", u.String())
				} else {
					resp.Header.Del("Service-Worker-Allowed")
				}
			}
			return nil
		},
		ErrorHandler: func(rw http.ResponseWriter, req *http.Request, e error) {
			// The cached port may be stale (editor reaped). Evict ONLY if the cache
			// still holds the failed port, so we never clobber a fresh port another
			// goroutine just stored, then report a transient error.
			if v, ok := editorPorts.Load(editorEnvironmentKey); ok && v.(editorPortEntry).port == port {
				editorPorts.Delete(editorEnvironmentKey)
			}
			rw.WriteHeader(http.StatusBadGateway)
			_, _ = rw.Write([]byte("editor connection failed"))
		},
	}

	// code-server holds a single long-lived WebSocket open for the editor/terminal
	// and makes no further /vscode HTTP requests during a session, so the
	// server-side idle timer (refreshed only by ensureEditorPort) would otherwise
	// expire and reap an actively-open editor mid-use. While this upgrade is being
	// proxied, periodically force an ensure to keep that timer warm; the ticker
	// stops as soon as the connection ends (tab closed), letting a truly idle
	// editor reap normally.
	if isWebSocketUpgrade(r) {
		stop := make(chan struct{})
		defer close(stop)
		go func() {
			t := time.NewTicker(editorPortTTL)
			defer t.Stop()
			for {
				select {
				case <-stop:
					return
				case <-t.C:
					kctx, cancel := context.WithTimeout(context.Background(), socketCallTimeout)
					_, _, _ = s.ensureEditorPort(kctx, username, true)
					cancel()
				}
			}
		}()
	}

	proxy.ServeHTTP(w, r)
}

// stripEditorMount removes only the proxy mount, retaining the exact escape
// spelling of the remaining path (including encoded slashes in file URIs).
func stripEditorMount(u *url.URL) {
	const prefix = "/vscode"
	if !strings.HasPrefix(u.Path, prefix+"/") {
		return
	}
	if u.RawPath != "" {
		escaped, cut := u.EscapedPath(), 0
		// EscapedPath guarantees valid escapes. The mount itself is ASCII, so each
		// encoded or literal byte consumes one byte of its decoded prefix.
		for range len(prefix) {
			if escaped[cut] == '%' {
				cut += 3
			} else {
				cut++
			}
		}
		u.RawPath = escaped[cut:]
	}
	u.Path = u.Path[len(prefix):]
}

// prefixEditorMount retains encoded path/query bytes while preventing rooted
// upstream dot segments from escaping the mount during browser normalization.
func prefixEditorMount(u *url.URL) bool {
	if !strings.HasPrefix(u.Path, "/") {
		return false
	}
	for _, segment := range strings.Split(strings.ReplaceAll(u.Path, "\\", "/"), "/") {
		if segment == "." || segment == ".." {
			return false
		}
	}
	u.Path = "/vscode" + u.Path
	if u.RawPath != "" {
		u.RawPath = "/vscode" + u.RawPath
	}
	return true
}

// forwardedProto is the scheme the browser used to reach webchat. webchat
// usually terminates TLS itself (r.TLS set), but behind an external TLS
// terminator the hop to us is plaintext and the terminator sets
// X-Forwarded-Proto — honor it (first value of a possible comma list) so the
// same-origin gate and code-server's asset URLs use the real external scheme
// rather than wrongly seeing "http" and 403'ing/ mis-building every request.
func forwardedProto(r *http.Request) string {
	if xf := r.Header.Get("X-Forwarded-Proto"); xf != "" {
		if i := strings.IndexByte(xf, ','); i >= 0 {
			xf = xf[:i]
		}
		if xf = strings.ToLower(strings.TrimSpace(xf)); xf != "" {
			return xf
		}
	}
	if r.TLS != nil {
		return "https"
	}
	return "http"
}

// isWebSocketUpgrade reports whether r is a WebSocket upgrade handshake.
func isWebSocketUpgrade(r *http.Request) bool {
	if !strings.EqualFold(r.Header.Get("Upgrade"), "websocket") {
		return false
	}
	for _, tok := range strings.Split(r.Header.Get("Connection"), ",") {
		if strings.EqualFold(strings.TrimSpace(tok), "upgrade") {
			return true
		}
	}
	return false
}

// hostNoDefaultPort lower-cases host and drops the port when it is the default
// for scheme, so "host:443"/"https" and a bare "host" compare equal (the common
// :443/:80 deployment, where the browser omits the default port from Origin but
// the Host header keeps it).
func hostNoDefaultPort(host, scheme string) string {
	host = strings.ToLower(host)
	h, p, err := net.SplitHostPort(host)
	if err != nil {
		return host // no explicit port
	}
	if (scheme == "https" && p == "443") || (scheme == "http" && p == "80") {
		return h
	}
	return net.JoinHostPort(h, p)
}

// sameOriginRequest is the cross-origin gate for privileged browser operations,
// including the /vscode proxy and onboarding account replacement. The browser
// reaches webchat at forwardedProto://r.Host; a request whose Origin resolves to
// a different scheme+host+port is cross-origin and rejected. Scheme and host are
// compared normalized (case-insensitive, default port stripped) so a same-origin
// request on :443/:80 — where the browser omits the default port from Origin —
// is not wrongly refused.
//
// A WebSocket upgrade MUST carry an Origin (browsers always send one on an
// upgrade), so a missing Origin on an upgrade is cross-origin and refused — this
// closes the cookie-only CSRF path to the editor terminal. A missing Origin on a
// non-upgrade request is allowed only for safe methods (top-level iframe
// navigations, asset GETs) or when the browser explicitly marks it same-origin
// via Sec-Fetch-Site, so a non-safe cross-origin call that omits Origin cannot
// slip through.
func sameOriginRequest(r *http.Request) bool {
	origin := strings.TrimSpace(r.Header.Get("Origin"))
	if origin == "" {
		if isWebSocketUpgrade(r) {
			return false
		}
		switch r.Method {
		case http.MethodGet, http.MethodHead, http.MethodOptions:
			return true
		}
		sfs := strings.ToLower(strings.TrimSpace(r.Header.Get("Sec-Fetch-Site")))
		return sfs == "same-origin" || sfs == "none"
	}
	ou, err := url.Parse(origin)
	if err != nil || ou.Host == "" {
		return false
	}
	exp := forwardedProto(r)
	return strings.EqualFold(ou.Scheme, exp) &&
		hostNoDefaultPort(ou.Host, exp) == hostNoDefaultPort(r.Host, exp)
}
