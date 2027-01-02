package providers


import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"strings"
	"sync"
	"time"

	"github.com/RakuenSoftware/aimee/server-go/modules/egress"
	"github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/busclient"
	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

// Resources is the core's existing credential and execution storage boundary.
// Provider identity, configuration, inheritance and credential-selection policy
// belong here; resource implementations do not make those decisions.
type Resources interface {
	Credential(context.Context, string, string, string, string) (string, error)
}
type Manager struct {
	store        *Store
	resources    Resources
	egress       egress.Executor
	config       Config
	metadata     *Metadata
	recoveryMu   sync.Mutex
	recoveredSig string
}

func NewManager(store *Store, resources Resources) *Manager {
	return &Manager{store: store, resources: resources, metadata: newMetadata(store.home)}
}

type Request struct {
	Operation          string `json:"operation"`
	Arguments          object `json:"arguments"`
	Actor              string `json:"actor"`
	SecretWriteAllowed bool   `json:"secret_write_allowed"`
	credentials        *[]credentialChange
}

func (m *Manager) Handle(inv ring.ModuleInvocation, body []byte) ([]byte, ring.ModuleStatus) {
	if inv.StageID != StageManage {
		return Rules(inv, body)
	}
	if inv.Cancelled() {
		return nil, ring.ModuleStatusCancelled
	}
	var req Request
	if json.Unmarshal(body, &req) != nil || req.Operation == "" {
		return nil, ring.ModuleStatusInvalidRequest
	}
	ctx, release := busclient.InvocationContext(context.Background(), inv.Remaining(30*time.Second), 25*time.Millisecond, inv.Cancelled)
	defer release()
	reply, err := m.Manage(ctx, req)
	if err != nil {
		reply = object{"status": "error", "message": err.Error(), "kind": errorKind(err)}
	}
	b, err := json.Marshal(reply)
	if err != nil {
		return nil, ring.ModuleStatusInternal
	}
	return b, ring.ModuleStatusOK
}
func (m *Manager) credential(ctx context.Context, req Request, name, key string) error {
	if key == "" || strings.HasPrefix(key, "$") {
		return nil
	}
	if !req.SecretWriteAllowed {
		return errors.New("providers: storing a credential requires an attested TLS or local connection")
	}
	if len(key) >= 4096 || strings.ContainsAny(key, "\x00\r\n") {
		return errors.New("invalid credential")
	}
	if m.resources == nil {
		return errors.New("credential service unavailable")
	}
	if req.credentials == nil {
		return errors.New("credential write outside a roster transaction")
	}
	*req.credentials = append(*req.credentials, credentialChange{name: name, secret: key})
	return nil
}
func (m *Manager) Manage(ctx context.Context, req Request) (object, error) {
	if req.Operation == "metadata.download" {
		return m.downloadMetadata(ctx)
	}
	if strings.HasPrefix(req.Operation, "metadata.") {
		return m.metadata.request(req.Operation, req.Arguments)
	}
	if err := m.ensureRecovered(ctx); err != nil {
		return nil, err
	}
	if req.Arguments == nil {
		req.Arguments = object{}
	}
	if strings.HasPrefix(req.Operation, "provider.") && req.Operation != "provider.connections" && req.Operation != "provider.save_connection" && req.Operation != "provider.remove_connection" && req.Operation != "provider.connection_models" {
		return m.catalog(ctx, req)
	}
	if req.Operation == "model.local" {
		return m.local(ctx, req)
	}
	read := req.Operation == "provider.connections" || req.Operation == "model.list" || req.Operation == "snapshot.load"
	if req.Operation == "model.roles" || req.Operation == "model.personas" {
		pos, opts := arguments(req.Arguments)
		read = len(pos) == 1 && opts["reset"] != "true"
	}
	if req.Operation == "provider.connection_models" || req.Operation == "model.probe" {
		reply, err := m.inspect(ctx, req)
		if req.Operation == "model.probe" && reply != nil {
			// Preserve the probe fields consumed by released native clients.
			if message := str(reply, "execution_error"); message != "" {
				reply["execution_message"] = message
			}
			if slots, ok := reply["slots"]; ok {
				reply["detected_slots"] = slots
			}
			if window, ok := reply["context_window"]; ok {
				reply["detected_context_window"] = window
			}
		}
		return reply, err
	}
	var codexDefault object
	var codexRevision string
	if req.Operation == "model.register_subscription" && str(req.Arguments, "vendor") == "codex" {
		var existing object
		var err error
		codexDefault, codexRevision, existing, err = m.prepareCodexSubscription(ctx)
		if err != nil || existing != nil {
			return existing, err
		}
	}
	changes := []credentialChange{}
	req.credentials = &changes
	result, err := m.store.transactionBeforeCommit(!read, func(root object) (reply object, err error) {
		var before object
		if !read {
			before = copyObject(root)
		}
		defer func() {
			if err == nil && !read {
				queueConcurrency(root, before)
			}
		}()
		switch req.Operation {
		case "model.register_subscription":
			if str(req.Arguments, "vendor") == "codex" {
				if find(rows(root, "models"), "codex") != nil {
					return object{"status": "ok", "agent": "codex"}, nil
				}
				if revision(root) != codexRevision {
					return nil, errors.New("configuration changed during Codex model discovery; retry registration")
				}
			}
			return subscription(root, str(req.Arguments, "vendor"), codexDefault)
		case "snapshot.load":
			config := copyObject(root)
			config["revision"] = revision(root)
			for _, model := range rows(config, "models") {
				model["catalog_provider_explicit"] = str(model, "catalog_provider") != ""
				model["catalog_provider"] = catalogProvider(model)
			}
			return object{"status": "ok", "config": config}, nil
		case "snapshot.save":
			expected := str(req.Arguments, "expected_revision")
			if len(rows(root, "models")) > 0 && expected != revision(root) {
				return nil, errors.New("model configuration changed; reload before saving")
			}

			config, ok := req.Arguments["config"].(map[string]any)
			if !ok {
				return nil, errors.New("config required")
			}
			models := rows(config, "models")
			if len(models) == 0 {
				models = rows(config, "agents")
			}
			if len(models) == 0 && len(rows(root, "models")) > 0 && !boolean(req.Arguments, "allow_empty", false) {
				return nil, errors.New("refusing to erase model roster without explicit removal")
			}
			// Legacy resource-plane callers round-trip only model records. Preserve the
			// independently managed connections and reapply their current authority.
			for _, model := range models {
				if old := find(rows(root, "models"), str(model, "name")); old != nil {
					for key, value := range old {
						if !nativeModelFields[key] {
							if key == "competence" && (str(model, "model") != str(old, "model") || str(model, "registration") != str(old, "registration")) {
								continue
							}
							if _, present := model[key]; !present {
								model[key] = value
							}
						}
					}
					for _, field := range []string{"context_window", "max_output"} {
						if number(old, field) != number(model, field) {
							delete(model, field+"_origin")
						}
					}
					if p := find(rows(root, "providers"), str(old, "registration")); p != nil {
						for _, field := range connectionFields {
							if field == "cli_cmd" {
								continue
							}
							if value, present := model[field]; present && fmt.Sprint(value) != fmt.Sprint(old[field]) {
								p[field] = value
							}
						}
					}
				}
				if value, present := model["catalog_provider_explicit"]; present && value == false {
					delete(model, "catalog_provider")
				}
				delete(model, "catalog_provider_explicit")
			}
			for _, model := range models {
				registration := str(model, "registration")
				if registration == "" {
					registration = str(model, "name")
				}
				model["registration"] = registration
				if p := find(rows(root, "providers"), registration); p != nil {
					if ref := str(model, "api_key"); strings.HasPrefix(ref, "$") {
						p["api_key_ref"] = ref
					}

					applyConnection(model, p)
				}
			}
			for k, v := range config {
				if k != "providers" && k != "agents" && k != "revision" {
					root[k] = v
				}
			}
			root["models"] = models
			return object{"status": "ok"}, nil
		case "provider.connections":
			out := []object{}
			for _, p := range rows(root, "providers") {
				count := 0
				for _, model := range rows(root, "models") {
					if owns(p, model) {
						count++
					}
				}
				view := object{"name": str(p, "name"), "provider": str(p, "provider"), "endpoint": str(p, "endpoint"), "auth_type": str(p, "auth_type"), "model_count": count}
				for _, field := range []string{"backend", "cli_kind", "cli_cmd", "session_reuse"} {
					if value, present := p[field]; present {
						view[field] = value
					}
				}
				out = append(out, view)
			}
			return object{"status": "ok", "providers": out}, nil
		case "provider.save_connection":
			return m.saveProvider(ctx, req, root)
		case "provider.remove_connection":
			return m.removeProvider(req, root)
		case "model.list":
			out := []object{}
			available := false
			def := str(root, "default_agent")
			for _, model := range rows(root, "models") {
				view := m.modelView(model)
				out = append(out, view)
				available = available || boolean(view, "delegate_available", false)
			}
			if p := find(rows(root, "models"), def); p == nil || !boolean(p, "enabled", true) {
				def = ""
				for _, p := range rows(root, "models") {
					if boolean(p, "enabled", true) {
						def = str(p, "name")
						break
					}
				}
			}
			return object{"status": "ok", "agents": out, "default_agent": def, "default_delegate": str(root, "default_delegate"), "any_delegate_available": available}, nil
		case "model.add", "model.set", "model.remove", "model.enable", "model.disable", "model.roles", "model.personas":
			return m.modelCommand(ctx, req, root)
		default:
			return nil, fmt.Errorf("unknown providers operation %q", req.Operation)
		}
	}, func() (func(), error) { return m.commitCredentials(ctx, changes) })
	if err == nil && !read {
		err = m.recoverConfig()
		if err == nil && result != nil {
			_, err = m.store.transaction(false, func(root object) (object, error) { result["revision"] = revision(root); return nil, nil })
		}
	}
	return result, err
}
func (m *Manager) saveProvider(ctx context.Context, req Request, root object) (object, error) {
	a := req.Arguments
	name, protocol, endpoint, auth := str(a, "name"), str(a, "provider"), str(a, "endpoint"), str(a, "auth_type")
	if name == "" || protocol == "" || !validText(name, 64) || !validText(protocol, 16) || !validText(endpoint, 512) || !validText(auth, 16) {
		return nil, errors.New("provider name and type are required and must fit their limits")
	}
	if endpoint == "" && protocol == "chatgpt" && auth == "codex-oauth" {
		endpoint = "https://chatgpt.com/backend-api/codex"
	}
	if endpoint == "" && protocol != "claude" && protocol != "claude-code" && auth != "claude-oauth" && auth != "gemini-oauth" && auth != "vibe-oauth" && str(a, "backend") != "provider-cli" {
		return nil, errors.New("provider endpoint required")
	}
	if strings.HasPrefix(endpoint, "-") {
		return nil, errors.New("provider endpoint cannot be a flag")
	}
	connections := rows(root, "providers")
	p := find(connections, name)
	create := boolean(a, "create", false)
	if create && p != nil {
		return nil, errors.New("provider name already exists")
	}
	if !create && p == nil {
		return nil, errors.New("provider not found")
	}
	if p == nil {
		if len(connections) >= maxModels {
			return nil, errors.New("maximum number of providers reached")
		}
		p = object{"name": name}
		connections = append(connections, p)
	}
	for _, model := range rows(root, "models") {
		if owns(p, model) && str(p, "provider") != protocol {
			return nil, errors.New("remove attached models before changing provider type")
		}
	}
	previousCommand := str(p, "cli_cmd")
	previousTransport := copyObject(p)
	if normalizeModel(previousTransport) == nil {
		previousCommand = str(previousTransport, "cli_cmd")
	}
	key := str(a, "api_key")
	transport := copyObject(p)
	transport["provider"], transport["endpoint"], transport["auth_type"] = protocol, endpoint, auth
	if err := applyConnectionTransport(transport, a); err != nil {
		return nil, err
	}
	_, commandRequested := a["cli_cmd"]
	updateInheritedCommand := commandRequested && previousCommand != str(transport, "cli_cmd")
	if err := m.credential(ctx, req, name, key); err != nil {
		return nil, err
	}
	if strings.HasPrefix(key, "$") {
		p["api_key_ref"] = key
	} else if key != "" {
		delete(p, "api_key_ref")
	}
	p["provider"], p["endpoint"], p["auth_type"] = protocol, endpoint, auth
	for _, field := range []string{"backend", "cli_kind", "cli_cmd", "session_reuse"} {
		if value, ok := transport[field]; ok {
			p[field] = value
		} else {
			delete(p, field)
		}
	}
	for _, model := range rows(root, "models") {
		if owns(p, model) {
			// Explicit connection edits update inherited commands. Distinct legacy
			// per-model executables remain intact during reads and unrelated edits.
			if updateInheritedCommand && str(model, "cli_cmd") == previousCommand {
				delete(model, "cli_cmd")
			}
			applyConnection(model, p)
		}
	}
	root["providers"] = connections
	return object{"status": "ok"}, nil
}
func (m *Manager) removeProvider(req Request, root object) (object, error) {
	name := str(req.Arguments, "name")
	p := find(rows(root, "providers"), name)
	if p == nil {
		return nil, errors.New("provider not found")
	}
	for _, model := range rows(root, "models") {
		if owns(p, model) && !boolean(req.Arguments, "remove_models", false) {
			return nil, errors.New("provider has models; confirm their removal")
		}
	}
	kept := []object{}
	for _, model := range rows(root, "models") {
		if owns(p, model) {
			removeReferences(root, str(model, "name"))
			queueCleanup(root, str(model, "name"))
		} else {
			kept = append(kept, model)
		}
	}
	root["models"] = kept
	connections := []object{}
	for _, p := range rows(root, "providers") {
		if str(p, "name") != name {
			connections = append(connections, p)
		}
	}
	root["providers"] = connections
	queueCleanup(root, name)
	repairDefault(root)
	return object{"status": "ok"}, nil
}
func removeReferences(root object, name string) {
	for _, field := range []string{"default_agent", "default_delegate"} {
		if str(root, field) == name {
			delete(root, field)
		}
	}
	chain := []string{}
	if old, ok := root["fallback_chain"].([]any); ok {
		for _, v := range old {
			if s, ok := v.(string); ok && s != name {
				chain = append(chain, s)
			}
		}
	}
	root["fallback_chain"] = chain
}
func repairDefault(root object) {
	if str(root, "default_agent") == "" && len(rows(root, "models")) > 0 {
		root["default_agent"] = str(rows(root, "models")[0], "name")
	}
}
