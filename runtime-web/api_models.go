package main

import (
	"context"
	"encoding/json"
	"fmt"
	"net/http"
	"strings"
	"time"
)

// registerModelRoutes wires the whole model-roster surface under one prefix.
// It is called once per spelling — "/api/models" and the pre-rename
// "/api/agents" — so the alias cannot drift from the canonical set: a route
// added here is served under both, or under neither.
func (s *server) registerModelRoutes(mux *http.ServeMux, prefix string) {
	mux.HandleFunc(prefix, s.requireAuth(s.handleModels))
	mux.HandleFunc("GET "+prefix+"/stats", s.requireAuth(s.handleModelStats))
	mux.HandleFunc("POST "+prefix+"/add", s.requireAuth(s.handleModelAdd))
	for op, method := range map[string]string{
		"remove":   "model.remove",
		"enable":   "model.enable",
		"disable":  "model.disable",
		"probe":    "model.probe",
		"roles":    "model.roles",
		"personas": "model.personas",
		"set":      "model.set",
	} {
		mux.HandleFunc("POST "+prefix+"/"+op, s.requireAuth(s.modelOpHandler(method)))
	}
	// Subscription-OAuth setup (Claude / Codex). `start` may install the vendor
	// CLI server-side, so it carries a much longer timeout than the poll/code hops.
	mux.HandleFunc("POST "+prefix+"/oauth/start", s.requireAuth(s.cliOauthHandler("model.cli_oauth_start", 180*time.Second)))
	mux.HandleFunc("POST "+prefix+"/oauth/code", s.requireAuth(s.cliOauthHandler("model.cli_oauth_code", 30*time.Second)))
	mux.HandleFunc("POST "+prefix+"/oauth/poll", s.requireAuth(s.cliOauthHandler("model.cli_oauth_poll", 15*time.Second)))
}

// handleModels proxies GET /api/models -> RPC model.list. The response carries
// the roster under BOTH `models` and `agents`: `agents` is the pre-rename key
// and is still emitted so a GUI build from before the rename keeps rendering.
func (s *server) handleModels(w http.ResponseWriter, r *http.Request) {
	resp, err := s.socketCallForRequest(r, map[string]any{"method": "model.list"})
	w.Header().Set("Content-Type", "application/json")
	if err != nil {
		writeJSONError(w, http.StatusBadGateway, "model service unavailable")
		return
	}
	// A server older than the rename answers under `agents`; accept either.
	roster, ok := resp["models"]
	if !ok {
		roster, ok = resp["agents"]
	}
	if !ok {
		writeJSONError(w, http.StatusBadGateway, "model service returned an invalid roster")
		return
	}
	var arr []json.RawMessage
	json.Unmarshal(roster, &arr)
	count := len(arr)
	// Unpinned browser sessions display the same configured primary the server uses.
	var defaultAgent string
	_ = json.Unmarshal(resp["default_agent"], &defaultAgent)
	json.NewEncoder(w).Encode(map[string]any{"models": arr, "agents": arr, "count": count,
		"default_agent": defaultAgent})
}

// handleModelStats proxies GET /api/models/stats -> RPC model.stats, returning
// the per-model run stats array ({stats:[{name,total_calls,successful_calls,
// failed_calls,success_rate,avg_latency_ms,tokens,cost}]}). Never errors hard:
// an empty roster or a stats-less server yields {"stats":[]} so the page renders.
func (s *server) handleModelStats(w http.ResponseWriter, r *http.Request) {
	resp, err := s.socketCallForRequest(r, map[string]any{"method": "model.stats"})
	w.Header().Set("Content-Type", "application/json")
	if err != nil || resp == nil {
		fmt.Fprint(w, `{"stats":[]}`)
		return
	}
	if stats, ok := resp["stats"]; ok {
		// Re-encode through the JSON writer (not string concatenation) so the
		// envelope is always well-formed for the page's getJSON parser.
		_ = json.NewEncoder(w).Encode(map[string]json.RawMessage{"stats": stats})
		return
	}
	fmt.Fprint(w, `{"stats":[]}`)
}

// modelOpHandler proxies a roster mutation (add/remove/enable/disable/probe) to
// its RPC method. The browser POSTs a CLI-style {"args":[...]} body mirroring the
// `aimee model <op>` argv (e.g. add -> [name,endpoint,model,"--provider","openai",
// "--roles","summarize,format"]; remove/enable/disable/probe -> [name]). The
// server's dispatch envelope is returned verbatim so the UI sees the same
// {status|error,...} shape the CLI would.
func (s *server) modelOpHandler(method string) http.HandlerFunc {
	return func(w http.ResponseWriter, r *http.Request) {
		var body struct {
			Args []string `json:"args"`
		}
		if r.Body != nil {
			_ = decodeBoundedJSON(r, &body)
		}
		req := map[string]any{"method": method}
		if body.Args != nil {
			req["args"] = body.Args
		}
		resp, err := s.socketCallForRequest(r, req)
		w.Header().Set("Content-Type", "application/json")
		if err != nil {
			writeJSONError(w, http.StatusBadGateway, err.Error())
			return
		}
		// resp is map[string]json.RawMessage; the values marshal back verbatim.
		_ = json.NewEncoder(w).Encode(resp)
	}
}

// cliOauthHandler proxies the browser's subscription-OAuth setup to the
// agent.cli_oauth_{start,code,poll} RPC ops — the Claude / Codex "sign in with
// your subscription" flow that installs + logs the vendor CLI in server-side and
// registers it as a primary-capable agent. The browser POSTs {vendor, session?,
// code?}; only those fields cross. The access token is minted, vaulted, and
// refreshed entirely server-side and never returns to the browser — the response
// carries only the verification URL, an optional device code, the opaque session
// handle, and the login state. `start`'s first call may install the vendor CLI
// (a cold `npm i -g` runs well past the default 10s socket timeout), so each op
// gets a timeout sized to its work.
func (s *server) cliOauthHandler(method string, timeout time.Duration) http.HandlerFunc {
	return func(w http.ResponseWriter, r *http.Request) {
		var body struct {
			Vendor  string `json:"vendor"`
			Session string `json:"session"`
			Code    string `json:"code"`
		}
		if r.Body != nil {
			_ = decodeBoundedJSON(r, &body)
		}
		w.Header().Set("Content-Type", "application/json")
		if body.Vendor == "" {
			writeJSONError(w, http.StatusBadRequest, "vendor required")
			return
		}
		req := map[string]any{"method": method, "vendor": body.Vendor}
		if body.Session != "" {
			req["session"] = body.Session
		}
		if body.Code != "" {
			req["code"] = body.Code
		}
		ctx, cancel := context.WithTimeout(r.Context(), timeout)
		defer cancel()
		resp, err := s.rpcV1Call(ctx, req)
		if err != nil {
			writeJSONError(w, http.StatusBadGateway, err.Error())
			return
		}
		_ = json.NewEncoder(w).Encode(resp)
	}
}

// argsHaveLiteralKey reports whether a CLI-style `model add` argv carries a
// LITERAL --key secret (as opposed to a "$ENV" reference, which is not a secret).
// Only a literal key must be sealed into the vault, so only then is the attested
// forwarding path required. Handles both "--key VAL" and "--key=VAL".
func argsHaveLiteralKey(args []string) bool {
	for i, a := range args {
		var val string
		switch {
		case a == "--key":
			if i+1 < len(args) {
				val = args[i+1]
			}
		case strings.HasPrefix(a, "--key="):
			val = strings.TrimPrefix(a, "--key=")
		default:
			continue
		}
		if v := strings.TrimSpace(val); v != "" && !strings.HasPrefix(v, "$") {
			return true
		}
	}
	return false
}

// handleModelAdd proxies POST /api/models/add. It mirrors modelOpHandler's
// {"args":[...]} body, but when the argv carries a LITERAL --key the secret must
// be sealed server-side. A plain UDS hop authenticates only as the (root) webchat
// process — an empty, un-writable vault principal — so the seal is refused. That
// one case is forwarded over the attested webuser channel (v1RequestWebuser:
// root-owned UDS peer + X-Aimee-Webuser) so aimee-server classifies the caller as
// webuser:<user>; when that principal holds the vault:write:server capability the
// key lands in the SHARED server vault. The /v1 bearer never enters webchat. A
// keyless add / $VAR reference needs no attested identity and takes the plain path.
func (s *server) handleModelAdd(w http.ResponseWriter, r *http.Request) {
	var body struct {
		Args []string `json:"args"`
	}
	if r.Body != nil {
		_ = decodeBoundedJSON(r, &body)
	}
	w.Header().Set("Content-Type", "application/json")

	req := map[string]any{"method": "model.add"}
	if body.Args != nil {
		req["args"] = body.Args
	}

	if !argsHaveLiteralKey(body.Args) {
		resp, err := s.socketCallForRequest(r, req)
		if err != nil {
			writeJSONError(w, http.StatusBadGateway, err.Error())
			return
		}
		_ = json.NewEncoder(w).Encode(resp)
		return
	}

	payload, err := json.Marshal(req)
	if err != nil {
		writeJSONError(w, http.StatusInternalServerError, "encode request")
		return
	}
	st, data, err := s.v1RequestWebuser(r.Context(), currentUser(r), http.MethodPost, "/v1/model/add", payload)
	if err != nil {
		writeJSONError(w, http.StatusBadGateway, err.Error())
		return
	}
	var msg map[string]json.RawMessage
	if len(data) > 0 {
		if uerr := json.Unmarshal(data, &msg); uerr != nil {
			writeJSONError(w, http.StatusBadGateway, "decode model.add response")
			return
		}
	}
	// Surface the server's dispatch error (e.g. the vault refusal) to the UI as
	// {"error": ...}; the Agents page reads res.error.
	if rerr := rpcError(msg); rerr != nil {
		writeJSONError(w, rpcErrorStatus(rerr), rerr.Error())
		return
	}
	if st != http.StatusOK {
		writeJSONError(w, http.StatusBadGateway, fmt.Sprintf("model add: status %d", st))
		return
	}
	_ = json.NewEncoder(w).Encode(msg)
}
