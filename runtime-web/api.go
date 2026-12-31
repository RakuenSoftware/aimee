package main

import (
	"context"
	"encoding/json"
	"fmt"
	"net/http"
	"strconv"
	"sync"

	"github.com/RakuenSoftware/aimee/server-go/modules/runtime-web/webcommon"
)

func (s *server) mcpStructured(r *http.Request, tool string, arguments map[string]any) (json.RawMessage, error) {
	if arguments == nil {
		arguments = map[string]any{}
	}
	resp, err := s.socketCallForRequest(r, map[string]any{
		"method":    "mcp.call",
		"tool":      tool,
		"arguments": arguments,
	})
	if err != nil {
		return nil, err
	}
	raw, ok := resp["structuredContent"]
	if !ok {
		return nil, fmt.Errorf("server response missing structuredContent")
	}
	return raw, nil
}

func writeJSON(w http.ResponseWriter, status int, v any) {
	webcommon.WriteJSON(w, status, v)
}

func writeJSONError(w http.ResponseWriter, status int, msg string) {
	webcommon.WriteJSONError(w, status, msg)
}

const (
	maxControlJSONBodyBytes = 1 << 20
	maxChatJSONBodyBytes    = 16 << 20
)

func decodeBoundedJSON(r *http.Request, dst any) error {
	return webcommon.DecodeJSONBounded(r, maxControlJSONBodyBytes, dst)
}

func decodeBoundedChatJSON(r *http.Request, dst any) error {
	return webcommon.DecodeJSONBounded(r, maxChatJSONBodyBytes, dst)
}

func decodeStrictBoundedJSON(r *http.Request, dst any) error {
	return webcommon.DecodeJSONStrictBounded(r, maxControlJSONBodyBytes, dst)
}

func (s *server) socketCallForRequest(r *http.Request, req map[string]any) (map[string]json.RawMessage, error) {
	ctx, cancel := context.WithTimeout(r.Context(), socketCallTimeout)
	defer cancel()
	return s.rpcV1Call(ctx, req)
}

// methodRoute is the first-class /v1 route backing a dispatch method.
type methodRoute struct {
	verb string
	path string
}

// methodRoutes maps each dispatch method webchat calls to its first-class /v1
// route. The server retired the generic POST /v1/rpc bridge once every method
// gained a real route (src/server/server_http_routes.inc); these mirror that
// table. GET routes take no body; POST routes carry their args in the body. The
// server's rh_dispatch_op returns the dispatch envelope ({status,data,...})
// byte-for-byte, so every caller's response parsing is unchanged.
var methodRoutes = map[string]methodRoute{
	// Dashboard read views (GET, no args).
	"dashboard.all":          {http.MethodGet, "/v1/dashboard/all"},
	"dashboard.delegations":  {http.MethodGet, "/v1/dashboard/delegations"},
	"dashboard.metrics":      {http.MethodGet, "/v1/dashboard/metrics"},
	"dashboard.logs":         {http.MethodGet, "/v1/dashboard/logs"},
	"dashboard.plans":        {http.MethodGet, "/v1/dashboard/plans"},
	"dashboard.traces":       {http.MethodGet, "/v1/dashboard/traces"},
	"dashboard.plugins":      {http.MethodGet, "/v1/dashboard/plugins"},
	"dashboard.memory_stats": {http.MethodGet, "/v1/dashboard/memory_stats"},
	"dashboard.onboard":      {http.MethodGet, "/v1/dashboard/onboard"},
	"plugin.list":            {http.MethodGet, "/v1/plugins"},
	"plugin.enable":          {http.MethodPost, "/v1/plugins/enable"},
	"plugin.disable":         {http.MethodPost, "/v1/plugins/disable"},
	// The model roster. A roster entry is one (endpoint, model) runtime target,
	// so both the tab and these ops are "model"; the separate per-model
	// capability metadata is `catalog.*`.
	"model.list":     {http.MethodGet, "/v1/model/list"},
	"model.stats":    {http.MethodGet, "/v1/model/stats"},
	"model.add":      {http.MethodPost, "/v1/model/add"},
	"model.remove":   {http.MethodPost, "/v1/model/remove"},
	"model.enable":   {http.MethodPost, "/v1/model/enable"},
	"model.disable":  {http.MethodPost, "/v1/model/disable"},
	"model.probe":    {http.MethodPost, "/v1/model/probe"},
	"model.set":      {http.MethodPost, "/v1/model/set"},
	"model.roles":    {http.MethodPost, "/v1/model/roles"},
	"model.personas": {http.MethodPost, "/v1/model/personas"},
	"hosts.list":     {http.MethodGet, "/v1/hosts"},
	"provider.list":  {http.MethodGet, "/v1/provider/list"},
	// Subscription-OAuth setup (Claude / Codex "sign in with your plan").
	"model.cli_oauth_start":    {http.MethodPost, "/v1/model/cli_oauth_start"},
	"model.cli_oauth_code":     {http.MethodPost, "/v1/model/cli_oauth_code"},
	"model.cli_oauth_poll":     {http.MethodPost, "/v1/model/cli_oauth_poll"},
	"collab_rules.list":        {http.MethodGet, "/v1/collab_rules"},
	"collab_rules.list_active": {http.MethodGet, "/v1/collab_rules/active"},
	// Mutations + arg-bearing calls (POST, body carries the args; the server
	// overrides the body's method from the matched route).
	"collab_rules.approve":    {http.MethodPost, "/v1/collab_rules/approve"},
	"collab_rules.reject":     {http.MethodPost, "/v1/collab_rules/reject"},
	"collab_rules.retire":     {http.MethodPost, "/v1/collab_rules/retire"},
	"lsp.diagnostics_summary": {http.MethodPost, "/v1/lsp/diagnostics_summary"},
	"index.list":              {http.MethodPost, "/v1/index/list"},
	"mcp.call":                {http.MethodPost, "/v1/mcp/call"},
}

// rpcV1Call dispatches a unary RPC over aimee-server's first-class /v1 HTTP
// routes (resolved from the request's method via methodRoutes) over the UDS.
// rh_dispatch_op returns the dispatch envelope byte-for-byte, so the decoded
// result matches the dispatch envelope; the root-owned UDS peer is
// kernel-attested, so no shared bearer is needed. The retired NDJSON transport is
// deliberately not a fallback because it required a persistent server.token.
func (s *server) rpcV1Call(ctx context.Context, req map[string]any) (map[string]json.RawMessage, error) {
	method, _ := req["method"].(string)
	route, ok := methodRoutes[method]
	if !ok {
		return nil, fmt.Errorf("no /v1 route for method %q", method)
	}

	var body []byte
	if route.verb != http.MethodGet {
		var err error
		if body, err = json.Marshal(req); err != nil {
			return nil, err
		}
	}

	st, data, err := s.v1Request(ctx, route.verb, route.path, body)
	if err != nil {
		return nil, err
	}
	var msg map[string]json.RawMessage
	if len(data) > 0 {
		if uerr := json.Unmarshal(data, &msg); uerr != nil {
			return nil, fmt.Errorf("decode %s response: %w", route.path, uerr)
		}
	}
	if st != http.StatusOK {
		if rerr := rpcError(msg); rerr != nil {
			return nil, rerr
		}
		return nil, fmt.Errorf("%s status %d", route.path, st)
	}
	if rerr := rpcError(msg); rerr != nil {
		return nil, rerr
	}
	return msg, nil
}

// handleAudit proxies GET /api/audit -> the PAGINATED dashboard.audit route,
// forwarding sanitized limit/offset query params and passing the server's
// {status,data,total,offset,limit} envelope straight through so the Logs page can
// page an arbitrarily large ledger (the response never overflows the server's
// per-request buffer).
func (s *server) handleAudit(w http.ResponseWriter, r *http.Request) {
	ctx, cancel := context.WithTimeout(r.Context(), socketCallTimeout)
	defer cancel()
	path := "/v1/dashboard/audit"
	limit, _ := strconv.Atoi(r.URL.Query().Get("limit"))
	offset, _ := strconv.Atoi(r.URL.Query().Get("offset"))
	if limit > 0 || offset > 0 {
		path = fmt.Sprintf("%s?limit=%d&offset=%d", path, limit, offset)
	}
	st, data, err := s.v1Request(ctx, http.MethodGet, path, nil)
	w.Header().Set("Content-Type", "application/json")
	if err != nil || st != http.StatusOK || len(data) == 0 {
		fmt.Fprint(w, `{"data":[],"total":0,"offset":0,"limit":0}`)
		return
	}
	w.Write(data)
}

func (s *server) fieldHandler(method, field, fallback string) http.HandlerFunc {
	return func(w http.ResponseWriter, r *http.Request) {
		resp, err := s.socketCallForRequest(r, map[string]any{"method": method})
		w.Header().Set("Content-Type", "application/json")
		if err != nil || resp == nil {
			fmt.Fprint(w, fallback)
			return
		}
		if data, ok := resp[field]; ok {
			w.Write(data)
		} else {
			fmt.Fprint(w, fallback)
		}
	}
}

func (s *server) handleDelegations(w http.ResponseWriter, r *http.Request) {
	s.fieldHandler("dashboard.delegations", "data", "[]")(w, r)
}

func (s *server) handleMetrics(w http.ResponseWriter, r *http.Request) {
	s.fieldHandler("dashboard.metrics", "data", "[]")(w, r)
}

func (s *server) dataArrayHandler(method string) http.HandlerFunc {
	return s.fieldHandler(method, "data", "[]")
}

func (s *server) dataObjectHandler(method string) http.HandlerFunc {
	return s.fieldHandler(method, "data", "{}")
}

func (s *server) handleDashboardAll(w http.ResponseWriter, r *http.Request) {
	embedded := s.cfg != nil && s.cfg.isEmbedded()
	var (
		sessionsRaw json.RawMessage
		sessionsOK  bool
		wg          sync.WaitGroup
	)
	if !embedded {
		user := currentUser(r)
		wg.Add(1)
		go func() {
			defer wg.Done()
			if sessions, serr := s.listChatSessions(user); serr == nil {
				if raw, merr := json.Marshal(sessions); merr == nil {
					sessionsRaw = raw
					sessionsOK = true
				}
			}
		}()
	}
	resp, err := s.socketCallForRequest(r, map[string]any{"method": "dashboard.all"})
	wg.Wait()
	w.Header().Set("Content-Type", "application/json")
	if err != nil || resp == nil {
		fmt.Fprintf(w, "{}")
		return
	}
	out := map[string]json.RawMessage{}
	for k, v := range resp {
		if k == "status" {
			continue
		}
		out[k] = v
	}
	// Active sessions are webchat-owned (not in the aimee-server dashboard.all),
	// so inject the current user's sessions for the dashboard's Sessions panel
	// unless webchat is disabled in embedded profile.
	if embedded {
		out["sessions"] = json.RawMessage(`[]`)
	} else if sessionsOK {
		out["sessions"] = sessionsRaw
	}
	json.NewEncoder(w).Encode(out)
}

func (s *server) handleLSPDiagnosticsSummary(w http.ResponseWriter, r *http.Request) {
	resp, err := s.socketCallForRequest(r, map[string]any{"method": "lsp.diagnostics_summary"})
	w.Header().Set("Content-Type", "application/json")
	if err != nil || resp == nil {
		fmt.Fprintf(w, `{"errors":0,"warnings":0,"active_servers":0}`)
		return
	}
	out := map[string]int{"errors": 0, "warnings": 0, "active_servers": 0}
	for _, k := range []string{"errors", "warnings", "active_servers"} {
		if v, ok := resp[k]; ok {
			var n float64
			if json.Unmarshal(v, &n) == nil {
				out[k] = int(n)
			}
		}
	}
	json.NewEncoder(w).Encode(out)
}

// handleProviderList proxies GET /api/providers/catalog -> RPC provider.list, the
// registry of providers aimee knows how to speak to (name, base URL, auth type,
// whether it can list its own models). Distinct from GET /api/agents, which
// reports what is CONFIGURED: this is the menu, that is the order.
func (s *server) handleProviderList(w http.ResponseWriter, r *http.Request) {
	resp, err := s.socketCallForRequest(r, map[string]any{"method": "provider.list", "all": true})
	w.Header().Set("Content-Type", "application/json")
	if err != nil {
		// Never hard-fail: the page still renders configured providers from
		// /api/agents, it just cannot offer the catalog of new ones.
		fmt.Fprintf(w, `{"providers":[]}`)
		return
	}
	_ = json.NewEncoder(w).Encode(resp)
}
