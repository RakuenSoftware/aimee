package main

import (
	"context"
	"encoding/json"
	"net/http"
	"net/http/httputil"
	"net/url"
	"strings"
	"sync"
)

type parsedV1Target struct {
	scheme string
	host   string
}

var (
	v1TargetCacheMu sync.RWMutex
	v1TargetCache   = map[string]parsedV1Target{}
)

func parseV1Target(baseURL string) (string, string) {
	v1TargetCacheMu.RLock()
	if cached, ok := v1TargetCache[baseURL]; ok {
		v1TargetCacheMu.RUnlock()
		return cached.scheme, cached.host
	}
	v1TargetCacheMu.RUnlock()

	target := parsedV1Target{scheme: "http", host: "aimee"}
	if u, err := url.Parse(baseURL); err == nil && u != nil && u.Host != "" {
		target.scheme = u.Scheme
		target.host = u.Host
	}
	v1TargetCacheMu.Lock()
	if len(v1TargetCache) >= 32 {
		v1TargetCache = map[string]parsedV1Target{}
	}
	v1TargetCache[baseURL] = target
	v1TargetCacheMu.Unlock()
	return target.scheme, target.host
}

func (s *server) openAIBearerOK(r *http.Request) bool {
	return s != nil && s.cfg != nil && (s.cfg.socketPath != "" || s.usesUpstreamV1()) && s.sessionUsername(r) != ""
}

func (s *server) handleOpenAIModels(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodGet && r.Method != http.MethodHead {
		writeJSONError(w, http.StatusMethodNotAllowed, "method not allowed")
		return
	}
	if !s.openAIBearerOK(r) {
		writeJSONError(w, http.StatusUnauthorized, "unauthorized")
		return
	}

	w.Header().Set("Content-Type", "application/json")

	// Prefer aimee-server's real /v1/models (the live agent/model list, already
	// OpenAI-shaped) over the legacy hardcoded entry. Fall back to the minimal
	// built-in list if the server is unreachable so the OpenAI-compatible
	// surface keeps answering.
	ctx, cancel := context.WithTimeout(r.Context(), socketCallTimeout)
	defer cancel()
	if st, data, err := s.v1Request(ctx, http.MethodGet, "/v1/models", nil); err == nil &&
		st == http.StatusOK && len(data) > 0 {
		w.Write(data)
		return
	}

	_ = json.NewEncoder(w).Encode(map[string]any{
		"object": "list",
		"data": []map[string]any{
			{
				"id":       "aimee",
				"object":   "model",
				"created":  0,
				"owned_by": "aimee",
			},
		},
	})
}

// proxyV1 forwards an OpenAI-surface request to aimee-server's real /v1 endpoint
// over the HTTP-UDS socket, streaming the response back so SSE chat completions
// flush incrementally (ReverseProxy disables buffering for text/event-stream).
// The webchat bearer is stripped before forwarding; the UDS is a trusted local
// channel that does not itself require the bearer.
// sessionUsername resolves the TRUSTED webchat identity (the Vault username from a
// server-validated session cookie), or "" when there is no valid session. This is
// the identity webchat already authenticated — not anything the client supplies.
func (s *server) sessionUsername(r *http.Request) string {
	if s == nil {
		return ""
	}
	if s.trustedProxy != nil {
		if username, ok := s.trustedProxy.Authenticate(r); ok {
			return username
		}
		return ""
	}
	if s.sessions == nil {
		return ""
	}
	cookie, err := r.Cookie("session")
	if err != nil {
		return ""
	}
	username, err := s.sessions.ValidateSession(cookie.Value)
	if err != nil {
		return ""
	}
	return strings.TrimSpace(username)
}

func (s *server) proxyV1(w http.ResponseWriter, r *http.Request, upstreamPath string) {
	transport, baseURL, isUpstream := s.v1EndpointTransport()
	if s.upstreamProfileConfigured() && !isUpstream {
		writeJSONError(w, http.StatusServiceUnavailable, "upstream aimee mTLS profile unavailable")
		return
	}
	targetScheme, targetHost := parseV1Target(baseURL)
	// All stamped identity is server-derived (never client-supplied): the Vault
	// username from a server-validated webchat session gives a TRUSTED per-user
	// principal/session so distinct webchat users do not collapse; an external
	// client with only the shared bearer (no session) attributes to the single
	// trusted "webchat" service account. The client-supplied OpenAI `user` field
	// is deliberately NOT used for attribution — it would let a client choose its
	// own audit identity, which is not trusted.
	webUser := s.sessionUsername(r)
	proxy := &httputil.ReverseProxy{
		Transport: transport,
		Director: func(req *http.Request) {
			req.URL.Scheme = targetScheme
			req.URL.Host = targetHost
			req.URL.Path = upstreamPath
			req.Host = targetHost
			// Strip the webchat bearer and reverse-proxy shared secret before
			// forwarding. CRITICAL: also strip any client-supplied X-Aimee-*
			// identity headers BEFORE stamping our own so an external client can
			// never spoof another principal.
			req.Header.Del("Authorization")
			req.Header.Del("Cookie")
			req.Header.Del(trustedProxySecretHeader)
			if s.trustedProxy != nil && s.trustedProxy.userHeader != "" {
				req.Header.Del(s.trustedProxy.userHeader)
			}
			req.Header.Del("X-Aimee-Proxy-Authorization")
			req.Header.Del("X-Aimee-Principal")
			req.Header.Del("X-Aimee-Source")
			req.Header.Del("X-Aimee-Session-Key")
			req.Header.Del("X-Aimee-Webuser")
			if !isUpstream && webUser != "" {
				req.Header.Set("X-Aimee-Source", "webchat")
				req.Header.Set("X-Aimee-Webuser", webUser)
				req.Header.Set("X-Aimee-Principal", "webchat:"+webUser)
				req.Header.Set("X-Aimee-Session-Key", "webchat:"+webUser)
			}
		},
		ModifyResponse: func(resp *http.Response) error {
			if strings.HasPrefix(strings.ToLower(resp.Header.Get("Content-Type")), "text/event-stream") {
				resp.Header.Set("X-Accel-Buffering", "no")
				resp.Header.Set("Cache-Control", "no-cache")
			}
			return nil
		},
		ErrorHandler: func(w http.ResponseWriter, _ *http.Request, _ error) {
			writeJSONError(w, http.StatusBadGateway, "aimee-server unavailable")
		},
	}
	proxy.ServeHTTP(w, r)
}

// openAIProxyHandler returns a POST handler that authenticates the webchat
// bearer and proxies the OpenAI-surface request to aimee-server's real /v1
// endpoint, backing the surface with live inference instead of a stub.
func (s *server) openAIProxyHandler(upstreamPath string) http.HandlerFunc {
	return func(w http.ResponseWriter, r *http.Request) {
		if r.Method != http.MethodPost {
			writeJSONError(w, http.StatusMethodNotAllowed, "method not allowed")
			return
		}
		if !s.openAIBearerOK(r) {
			writeJSONError(w, http.StatusUnauthorized, "unauthorized")
			return
		}
		s.proxyV1(w, r, upstreamPath)
	}
}

// handleOpenAIChatCompletions backs the OpenAI /v1/chat/completions surface with
// aimee-server's real endpoint (streaming and non-streaming), completing the
// HTTP chat round-trip for external OpenAI-compatible clients.
func (s *server) handleOpenAIChatCompletions(w http.ResponseWriter, r *http.Request) {
	s.openAIProxyHandler("/v1/chat/completions")(w, r)
}
