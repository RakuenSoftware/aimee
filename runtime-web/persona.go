package main

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"github.com/RakuenSoftware/aimee/server-go/thinclient"
	"io"
	"net/http"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"time"
)

var errUpstreamProfileUnavailable = errors.New("embedded upstream mTLS profile is not ready")

type upstreamProfileCacheEntry struct {
	ready     bool
	bearer    string
	certStamp string
	checkedAt time.Time
}

var (
	upstreamProfileCacheMu   sync.Mutex
	upstreamProfileRefreshMu sync.Mutex
	upstreamProfileCache     = map[string]upstreamProfileCacheEntry{}
)

const upstreamProfileCacheTTL = 5 * time.Second

// enrolledProfileStat validates that dir contains non-symlink mTLS client
// certificate, private key, and pinned CA bundle suitable for
// thinclient.Transport, returning a compact mtime/size fingerprint so cert
// rotations or re-enrollments invalidate cached transports without a restart.
func enrolledProfileStat(dir string) (bool, string) {
	if strings.TrimSpace(dir) == "" {
		return false, ""
	}
	var stamp strings.Builder
	for i, rel := range []string{"tls/client.crt", "tls/client.key", "remote-ca.pem"} {
		info, err := os.Lstat(filepath.Join(dir, rel))
		if err != nil || !info.Mode().IsRegular() {
			return false, ""
		}
		if i > 0 {
			stamp.WriteByte('|')
		}
		fmt.Fprintf(&stamp, "%d:%d", info.ModTime().UnixNano(), info.Size())
	}
	return true, stamp.String()
}

// enrolledProfileReady returns true when dir contains a non-symlink mTLS client
// certificate, private key, and pinned CA bundle suitable for thinclient.Transport.
func enrolledProfileReady(dir string) bool {
	ready, _ := enrolledProfileStat(dir)
	return ready
}

// readRemoteConfBearer extracts the optional line-2 bearer token from an
// enrolled thin-client profile's remote.conf (if present).
func readRemoteConfBearer(dir string) string {
	raw, err := os.ReadFile(filepath.Join(dir, "remote.conf"))
	if err != nil {
		return ""
	}
	lines := strings.Split(strings.ReplaceAll(string(raw), "\r\n", "\n"), "\n")
	if len(lines) < 2 {
		return ""
	}
	return strings.TrimSpace(lines[1])
}

func cachedUpstreamProfile(dir string) (bool, string, string) {
	dir = strings.TrimSpace(dir)
	if dir == "" {
		return false, "", ""
	}
	now := time.Now()
	upstreamProfileCacheMu.Lock()
	if entry, ok := upstreamProfileCache[dir]; ok && now.Sub(entry.checkedAt) < upstreamProfileCacheTTL {
		upstreamProfileCacheMu.Unlock()
		return entry.ready, entry.bearer, entry.certStamp
	}
	upstreamProfileCacheMu.Unlock()

	upstreamProfileRefreshMu.Lock()
	defer upstreamProfileRefreshMu.Unlock()
	now = time.Now()
	upstreamProfileCacheMu.Lock()
	if entry, ok := upstreamProfileCache[dir]; ok && now.Sub(entry.checkedAt) < upstreamProfileCacheTTL {
		upstreamProfileCacheMu.Unlock()
		return entry.ready, entry.bearer, entry.certStamp
	}
	upstreamProfileCacheMu.Unlock()

	ready, certStamp := enrolledProfileStat(dir)
	bearer := ""
	if ready {
		bearer = readRemoteConfBearer(dir)
	}
	upstreamProfileCacheMu.Lock()
	upstreamProfileCache[dir] = upstreamProfileCacheEntry{
		ready:     ready,
		bearer:    bearer,
		certStamp: certStamp,
		checkedAt: time.Now(),
	}
	upstreamProfileCacheMu.Unlock()
	return ready, bearer, certStamp
}

// upstreamProfileConfigured reports whether this embedded runtime-web instance
// has an explicit paired full-fat upstream URL AND enrolled profile directory.
// When true, a transient profile failure (missing/unreadable cert) must fail
// closed instead of silently falling back to local UDS split-brain state.
func (s *server) upstreamProfileConfigured() bool {
	return s != nil && s.cfg != nil && s.cfg.isEmbedded() &&
		strings.HasPrefix(s.cfg.upstreamURL, "https://") &&
		strings.TrimSpace(s.cfg.upstreamProfileDir) != ""
}

// usesUpstreamV1 reports whether this embedded runtime-web instance is actively
// forwarding /v1 API traffic to a paired full-fat Aimee server over mTLS.
func (s *server) usesUpstreamV1() bool {
	if !s.upstreamProfileConfigured() {
		return false
	}
	ready, _, _ := cachedUpstreamProfile(s.cfg.upstreamProfileDir)
	return ready
}

type v1TransportKey struct {
	endpoint       string
	bearer         string
	tlsHome        string
	certStamp      string
	connectTimeout time.Duration
}

var (
	v1TransportCacheMu sync.Mutex
	v1TransportCache   = map[v1TransportKey]*thinclient.Transport{}
	v1HTTPClientCache  = map[*thinclient.Transport]*http.Client{}
)

func cachedV1Transport(key v1TransportKey) *thinclient.Transport {
	v1TransportCacheMu.Lock()
	defer v1TransportCacheMu.Unlock()
	if tr, ok := v1TransportCache[key]; ok {
		return tr
	}
	if len(v1TransportCache) >= 16 {
		v1TransportCache = map[v1TransportKey]*thinclient.Transport{}
		v1HTTPClientCache = map[*thinclient.Transport]*http.Client{}
	}
	tr := &thinclient.Transport{
		Endpoint:       key.endpoint,
		Bearer:         key.bearer,
		TLSHome:        key.tlsHome,
		ConnectTimeout: key.connectTimeout,
	}
	v1TransportCache[key] = tr
	v1HTTPClientCache[tr] = &http.Client{Transport: tr}
	return tr
}

func cachedV1HTTPClient(tr *thinclient.Transport) *http.Client {
	v1TransportCacheMu.Lock()
	defer v1TransportCacheMu.Unlock()
	if c, ok := v1HTTPClientCache[tr]; ok {
		return c
	}
	c := &http.Client{Transport: tr}
	if len(v1HTTPClientCache) < 32 {
		v1HTTPClientCache[tr] = c
	}
	return c
}

// v1EndpointTransport returns the thinclient.Transport, request base URL, and
// whether traffic is routed to a remote full-fat upstream server.
func (s *server) v1EndpointTransport() (*thinclient.Transport, string, bool) {
	if s != nil && s.cfg != nil && s.cfg.isEmbedded() && strings.HasPrefix(s.cfg.upstreamURL, "https://") {
		if ready, bearer, certStamp := cachedUpstreamProfile(s.cfg.upstreamProfileDir); ready {
			ep := strings.TrimRight(s.cfg.upstreamURL, "/")
			return cachedV1Transport(v1TransportKey{
				endpoint:       ep,
				bearer:         bearer,
				tlsHome:        s.cfg.upstreamProfileDir,
				certStamp:      certStamp,
				connectTimeout: 10 * time.Second,
			}), ep, true
		}
	}
	sock := s.aimeeHTTPSockPath()
	return cachedV1Transport(v1TransportKey{
		endpoint:       "unix:" + sock,
		connectTimeout: 5 * time.Second,
	}), "http://aimee", false
}

// setSessionCookie sets or clears the runtime-web session cookie scoped to
// cfg.cookiePath() and marked Secure when either direct TLS or an HTTPS
// reverse proxy is terminating the connection.
func (s *server) setSessionCookie(w http.ResponseWriter, r *http.Request, value string, maxAge int) {
	secure := (s.cfg != nil && s.cfg.tlsEnabled()) || (r != nil && forwardedProto(r) == "https")
	cookie := &http.Cookie{
		Name:     "session",
		Value:    value,
		Path:     s.cfg.cookiePath(),
		HttpOnly: true,
		Secure:   secure,
		SameSite: http.SameSiteStrictMode,
		MaxAge:   maxAge,
	}
	if maxAge < 0 {
		cookie.Expires = time.Unix(0, 0)
	}
	http.SetCookie(w, cookie)
}

// aimeeHTTPSockPath returns the path to aimee-server's /v1 HTTP-over-UDS socket,
// which lives alongside the RPC socket in the aimee config dir.
func (s *server) aimeeHTTPSockPath() string {
	return filepath.Join(filepath.Dir(s.cfg.socketPath), "aimee-http.sock")
}

// aimeeHTTPSockPathFor returns the canonical /v1 HTTP-over-UDS socket path for
// all routes so workflow endpoints never bypass canonical admission.
func (s *server) aimeeHTTPSockPathFor(_ string) string {
	return s.aimeeHTTPSockPath()
}

// safeSingleSegment extracts a single path segment after prefix, rejecting
// empty values, path separators, traversal sequences, and percent escapes.
func safeSingleSegment(path, prefix string) (string, bool) {
	seg := strings.TrimPrefix(path, prefix)
	if seg == "" || strings.Contains(seg, "/") || strings.Contains(seg, "..") || strings.Contains(seg, "%") {
		return "", false
	}
	return seg, true
}

// readBoundedBody applies an explicit memory bound before proxying a request to
// either local control plane. Every state-changing proxy must opt into a finite
// route-specific limit; socket timeouts do not protect against a streaming body.
func readBoundedBody(w http.ResponseWriter, r *http.Request, limit int64) ([]byte, bool) {
	r.Body = http.MaxBytesReader(w, r.Body, limit)
	body, err := io.ReadAll(r.Body)
	if err != nil {
		if _, oversized := err.(*http.MaxBytesError); oversized {
			writeJSONError(w, http.StatusRequestEntityTooLarge, "request too large")
			return nil, false
		}
		writeJSONError(w, http.StatusBadRequest, "invalid request body")
		return nil, false
	}
	return body, true
}

// maxV1ResponseBytes bounds /v1 UDS replies buffered into memory.
const maxV1ResponseBytes = 64 << 20

// v1RequestDo performs an HTTP request against aimee-server's /v1 API over its
// Unix socket (or paired full-fat upstream mTLS endpoint in embedded mode) with
// optional extra headers and a bounded response body read.
func (s *server) v1RequestDo(ctx context.Context, method, path string, body []byte, timeout time.Duration, headers map[string]string) (int, []byte, http.Header, error) {
	return s.v1RequestDoInternal(ctx, method, path, body, timeout, headers, true)
}

func (s *server) v1RequestDoInternal(ctx context.Context, method, path string, body []byte, timeout time.Duration, headers map[string]string, wantHeaders bool) (int, []byte, http.Header, error) {
	transport, baseURL, isUpstream := s.v1EndpointTransport()
	if s.upstreamProfileConfigured() && !isUpstream {
		return http.StatusServiceUnavailable, nil, nil, errUpstreamProfileUnavailable
	}
	client := cachedV1HTTPClient(transport)
	reqCtx := ctx
	if timeout > 0 {
		var cancel context.CancelFunc
		reqCtx, cancel = context.WithTimeout(ctx, timeout)
		defer cancel()
	}
	var rdr io.Reader
	if body != nil {
		rdr = bytes.NewReader(body)
	}
	req, err := http.NewRequestWithContext(reqCtx, method, baseURL+path, rdr)
	if err != nil {
		return 0, nil, nil, err
	}
	if body != nil {
		req.Header.Set("Content-Type", "application/json")
	}
	for k, v := range headers {
		// Do not forward local-UDS-only root-attested headers over remote mTLS;
		// the upstream full-fat server authenticates the mTLS client certificate.
		if isUpstream && (strings.EqualFold(k, "X-Aimee-Webuser") ||
			strings.EqualFold(k, "X-Aimee-Principal") ||
			strings.EqualFold(k, "X-Aimee-Workflow-Operator")) {
			continue
		}
		req.Header.Set(k, v)
	}
	resp, err := client.Do(req)
	if err != nil {
		return 0, nil, nil, err
	}
	defer resp.Body.Close()
	var respHdr http.Header
	if wantHeaders {
		respHdr = resp.Header.Clone()
	}
	data, err := io.ReadAll(io.LimitReader(resp.Body, maxV1ResponseBytes+1))
	if err != nil {
		return resp.StatusCode, nil, respHdr, err
	}
	if len(data) > maxV1ResponseBytes {
		return resp.StatusCode, nil, respHdr, fmt.Errorf("aimee /v1 response exceeded %d bytes", maxV1ResponseBytes)
	}
	return resp.StatusCode, data, respHdr, nil
}

// v1Request performs an HTTP request against aimee-server's /v1 API over its
// Unix socket. Personas (like all new client↔server features) are reached over
// /v1, never the legacy RPC socket. Returns status, body, and a transport error.
func (s *server) v1Request(ctx context.Context, method, path string, body []byte) (int, []byte, error) {
	// Bound the call at socketCallTimeout by default, but let a caller that passed
	// a longer ctx deadline (e.g. the subscription-OAuth `start` proxy, whose first
	// call installs the vendor CLI server-side) extend it. Never shorten below the
	// default floor, so every existing 10s-ctx caller is unaffected.
	timeout := socketCallTimeout
	if dl, ok := ctx.Deadline(); ok {
		if d := time.Until(dl); d > timeout {
			timeout = d
		}
	}
	status, data, _, err := s.v1RequestDoInternal(ctx, method, path, body, timeout, nil, false)
	return status, data, err
}

// proxyV1JSON forwards a bounded request to aimee-server's /v1 API and writes
// the upstream JSON status + payload verbatim (or a 502 JSON error on transport failure).
func (s *server) proxyV1JSON(w http.ResponseWriter, r *http.Request, method, v1path string, body []byte, withWebuser bool, unavailableMsg string) {
	ctx, cancel := context.WithTimeout(r.Context(), socketCallTimeout)
	defer cancel()
	var (
		st   int
		data []byte
		err  error
	)
	if withWebuser {
		st, data, err = s.v1RequestWebuser(ctx, currentUser(r), method, v1path, body)
	} else {
		st, data, err = s.v1Request(ctx, method, v1path, body)
	}
	if err != nil {
		writeJSONError(w, http.StatusBadGateway, unavailableMsg)
		return
	}
	w.Header().Set("Content-Type", "application/json")
	w.WriteHeader(st)
	_, _ = w.Write(data)
}

// proxyNamedV1Item handles GET/PUT/DELETE for single-segment /api/<res>/<name>
// routes backed by aimee-server's /v1/<res>/<name> routes.
func (s *server) proxyNamedV1Item(w http.ResponseWriter, r *http.Request, apiPrefix, v1Prefix, badNameMsg, unavailableMsg string) {
	seg, ok := safeSingleSegment(r.URL.Path, apiPrefix)
	if !ok {
		writeJSONError(w, http.StatusBadRequest, badNameMsg)
		return
	}
	var body []byte
	switch r.Method {
	case http.MethodGet, http.MethodDelete:
	case http.MethodPut:
		body, ok = readBoundedBody(w, r, maxControlJSONBodyBytes)
		if !ok {
			return
		}
	default:
		writeJSONError(w, http.StatusMethodNotAllowed, "method not allowed")
		return
	}
	s.proxyV1JSON(w, r, r.Method, v1Prefix+seg, body, false, unavailableMsg)
}

// handleChatPersonas proxies GET /v1/personas — the list the UI selector renders.
// Degrades to an empty list so the selector can hide itself when aimee-server is
// unreachable rather than erroring the page.
func (s *server) handleChatPersonas(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodGet {
		writeJSONError(w, http.StatusMethodNotAllowed, "method not allowed")
		return
	}
	ctx, cancel := context.WithTimeout(r.Context(), socketCallTimeout)
	defer cancel()
	st, data, err := s.v1Request(ctx, http.MethodGet, "/v1/personas", nil)
	w.Header().Set("Content-Type", "application/json")
	if err != nil || st != http.StatusOK {
		fmt.Fprintf(w, `{"personas":[]}`)
		return
	}
	w.Write(data)
}

// handleChatPersonaItem proxies per-persona show/upsert/delete so the Workflows
// tab can manage personas directly (the engine's persona files are the source of
// truth). It forwards to aimee-server's admin-gated /v1/personas/<name> routes
// over the trusted UDS (same path the workflow save uses), returning status +
// body verbatim:
//
//	GET    /api/chat/personas/<name>  -> show (full definition for the edit form)
//	PUT    /api/chat/personas/<name>  -> create or edit (upsert from JSON body)
//	DELETE /api/chat/personas/<name>  -> remove (built-ins reset to the default)
func (s *server) handleChatPersonaItem(w http.ResponseWriter, r *http.Request) {
	s.proxyNamedV1Item(w, r, "/api/chat/personas/", "/v1/personas/", "bad persona name", "persona service unreachable")
}

// handleChatPersona reads or sets the active persona for a browser session:
//
//	GET  /api/chat/persona?sid=<id>   → the session's persona (else durable default)
//	POST /api/chat/persona {sid,name} → set it (sticky; both the chat system prompt
//	                                    and delegate-policy enforcement honor it)
//
// Setting goes through aimee-server's per-session store (POST /v1/sessions/<id>/
// persona), so a webchat conversation behaves exactly like a TUI session.
func (s *server) handleChatPersona(w http.ResponseWriter, r *http.Request) {
	w.Header().Set("Content-Type", "application/json")
	ctx, cancel := context.WithTimeout(r.Context(), socketCallTimeout)
	defer cancel()

	switch r.Method {
	case http.MethodGet:
		sid := r.URL.Query().Get("sid")
		path := "/v1/persona"
		if sid != "" {
			path = "/v1/sessions/" + sid + "/persona"
		}
		st, data, err := s.v1Request(ctx, http.MethodGet, path, nil)
		if err != nil {
			writeJSONError(w, http.StatusServiceUnavailable, "persona selection unavailable")
			return
		}
		if st != http.StatusOK {
			writeJSONError(w, st, upstreamSafeErrorMessage(data, "could not load persona selection"))
			return
		}
		w.Write(data)
	case http.MethodPost:
		var req struct {
			Sid  string `json:"sid"`
			Name string `json:"name"`
		}
		if err := decodeBoundedJSON(r, &req); err != nil || req.Sid == "" || req.Name == "" {
			writeJSONError(w, http.StatusBadRequest, "sid and name required")
			return
		}
		body, _ := json.Marshal(map[string]string{"name": req.Name})
		st, data, err := s.v1Request(ctx, http.MethodPost, "/v1/sessions/"+req.Sid+"/persona", body)
		if err != nil {
			writeJSONError(w, http.StatusServiceUnavailable, "aimee-server unavailable")
			return
		}
		if st == http.StatusNotFound {
			writeJSONError(w, http.StatusNotFound, "unknown persona")
			return
		}
		if st != http.StatusOK {
			writeJSONError(w, browserUpstreamStatus(st), upstreamSafeErrorMessage(data, "failed to set persona"))
			return
		}
		w.Write(data)
	default:
		writeJSONError(w, http.StatusMethodNotAllowed, "method not allowed")
	}
}

// handleChatPrimary reads or sets the ACTIVE PRIMARY AGENT for a browser
// session — the agent that serves this tab's turns:
//
//	GET  /api/chat/primary?sid=<id>    → {"agent":"<name>"} ("" = not pinned, so
//	                                      the turn falls back to the configured
//	                                      default; /api/agents reports which)
//	POST /api/chat/primary {sid,agent} → pin it for this session
//
// This is the agent analog of handleChatPersona and uses the same server-side
// per-session store (POST /v1/sessions/<id>/primary), which chat_stream_worker
// consults before cfg.provider — so switching the agent takes effect on the next
// turn without touching durable config or affecting other tabs.
func (s *server) handleChatPrimary(w http.ResponseWriter, r *http.Request) {
	w.Header().Set("Content-Type", "application/json")
	ctx, cancel := context.WithTimeout(r.Context(), socketCallTimeout)
	defer cancel()

	switch r.Method {
	case http.MethodGet:
		sid := r.URL.Query().Get("sid")
		if sid == "" {
			// No session yet (a fresh tab): nothing is pinned by definition.
			fmt.Fprintf(w, `{"agent":""}`)
			return
		}
		st, data, err := s.v1RequestWebuser(ctx, currentUser(r), http.MethodGet, "/v1/sessions/"+sid+"/primary", nil)
		if err != nil {
			writeJSONError(w, http.StatusServiceUnavailable, "primary agent selection unavailable")
			return
		}
		if st != http.StatusOK {
			writeJSONError(w, st, upstreamSafeErrorMessage(data, "could not load primary agent selection"))
			return
		}
		w.Write(data)
	case http.MethodPost:
		var req struct {
			Sid   string `json:"sid"`
			Agent string `json:"agent"`
		}
		if err := decodeBoundedJSON(r, &req); err != nil || req.Sid == "" || req.Agent == "" {
			writeJSONError(w, http.StatusBadRequest, "sid and agent required")
			return
		}
		body, _ := json.Marshal(map[string]string{"agent": req.Agent})
		st, data, err := s.v1RequestWebuser(ctx, currentUser(r), http.MethodPost, "/v1/sessions/"+req.Sid+"/primary", body)
		if err != nil {
			writeJSONError(w, http.StatusServiceUnavailable, "aimee-server unavailable")
			return
		}
		if st != http.StatusOK {
			writeJSONError(w, browserUpstreamStatus(st), upstreamSafeErrorMessage(data, "failed to set the primary agent"))
			return
		}
		w.Write(data)
	default:
		writeJSONError(w, http.StatusMethodNotAllowed, "method not allowed")
	}
}
