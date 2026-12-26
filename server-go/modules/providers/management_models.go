package providers

import (
	"context"
	"encoding/json"
	"errors"
	"math"
	"strconv"
	"strings"
)

func splitCSV(v string) []string {
	out := []string{}
	for _, part := range strings.Split(v, ",") {
		if part = strings.TrimSpace(part); part != "" {
			out = append(out, part)
		}
	}
	return out
}

var defaultRoles = []string{"code", "explain", "refactor", "draft", "execute", "summarize", "format", "reason", "search"}

func arguments(a object) ([]string, map[string]string) {
	all := []string{}
	switch v := a["args"].(type) {
	case []any:
		for _, s := range v {
			if text, ok := s.(string); ok {
				all = append(all, text)
			}
		}
	case []string:
		all = v
	}
	pos := []string{}
	opts := map[string]string{}
	for i := 0; i < len(all); i++ {
		v := all[i]
		if !strings.HasPrefix(v, "--") {
			pos = append(pos, v)
			continue
		}
		v = strings.TrimPrefix(v, "--")
		if k, val, ok := strings.Cut(v, "="); ok {
			opts[k] = val
			continue
		}
		if v == "default" || v == "delegate-default" || v == "disabled" || v == "reset" || v == "no-run" || v == "no-probe" || v == "no-tools" || v == "no-fallback" {
			opts[v] = "true"
		} else if i+1 < len(all) {
			i++
			opts[v] = all[i]
		} else {
			opts[v] = ""
		}
	}
	return pos, opts
}
func (m *Manager) modelCommand(ctx context.Context, req Request, root object) (object, error) {
	pos, opts := arguments(req.Arguments)
	if len(pos) == 0 || pos[0] == "" {
		return nil, errors.New("model name required")
	}
	name := pos[0]
	models := rows(root, "models")
	model := find(models, name)
	if req.Operation == "model.add" {
		if len(pos) < 3 {
			return nil, errors.New("usage: agent add <name> <endpoint> <model>")
		}
		if !validText(name, 64) || pos[2] == "" || !validText(pos[2], 128) {
			return nil, errors.New("model id or name is empty or too long")
		}
		p := find(rows(root, "providers"), opts["registration"])
		if _, ok := opts["registration"]; ok && p == nil {
			return nil, errors.New("provider not found")
		}
		if p != nil {
			for _, field := range []string{"provider", "endpoint", "auth-type", "auth-cmd", "key"} {
				if _, ok := opts[field]; ok {
					return nil, errors.New("connection settings are inherited from the provider")
				}
			}
		}
		if p != nil && model != nil {
			return nil, errors.New("model name already exists")
		}
		if model == nil {
			if len(models) >= maxModels {
				return nil, errors.New("maximum number of agents reached")
			}
			model = object{}
			models = append(models, model)
		} else {
			for key := range model {
				delete(model, key)
			}
		}
		model["name"], model["endpoint"], model["model"], model["provider"], model["auth_type"] = name, pos[1], pos[2], "openai", "bearer"
		model["enabled"], model["max_turns"], model["max_parallel"], model["roles"], model["tools_enabled"] = opts["disabled"] != "true", -1, 3, defaultRoles, true
		if p != nil {
			applyConnection(model, p)
		}
	} else if model == nil {
		return nil, errors.New("agent not found")
	}
	if req.Operation == "model.set" && str(model, "registration") != "" {
		for _, field := range []string{"provider", "endpoint", "auth-type", "auth-cmd", "key"} {
			if _, ok := opts[field]; ok {
				return nil, errors.New("edit connection settings through the provider connection")
			}
		}
	}

	switch req.Operation {
	case "model.remove":
		kept := []object{}
		for _, item := range models {
			if str(item, "name") != name {
				kept = append(kept, item)
			}
		}
		root["models"] = kept
		removeReferences(root, name)
		repairDefault(root)
		return object{"status": "ok", "name": name, "removed": true}, nil
	case "model.enable", "model.disable":
		model["enabled"] = req.Operation == "model.enable"
	case "model.roles", "model.personas":
		field := strings.TrimPrefix(req.Operation, "model.")
		if len(pos) > 1 {
			model[field] = splitCSV(pos[1])
		} else if opts["reset"] == "true" {
			if field == "roles" {
				model[field] = defaultRoles
			} else {
				model[field] = []string{"all"}
			}
		}
	default:
		var injectRespond *bool
		if raw, ok := opts["inject-respond-tool"]; ok {
			var value bool
			switch raw {
			case "on", "true", "1":
				value = true
			case "off", "false", "0":
				value = false
			default:
				return nil, errors.New("inject-respond-tool must be on or off")
			}
			injectRespond = &value
		}
		if v, ok := opts["model"]; ok && v != str(model, "model") {
			delete(model, "competence")
		}
		if raw, ok := opts["competence"]; ok {
			var evidence map[string]any
			if json.Unmarshal([]byte(raw), &evidence) != nil || evidence == nil {
				return nil, errors.New("competence must be a JSON object of role assessments")
			}
			model["competence"] = evidence
			delete(model, "competence_model")
		}
		for option, field := range map[string]string{"model": "model", "endpoint": "endpoint", "provider": "provider", "auth-type": "auth_type", "auth-cmd": "auth_cmd"} {
			if v, ok := opts[option]; ok {
				model[field] = v
			}
		}
		for _, option := range []string{"effort", "reasoning-effort"} {
			if v, ok := opts[option]; ok {
				effort := strings.ToLower(strings.TrimSpace(v))
				if effort == "" || effort == "default" || effort == "unset" {
					delete(model, "reasoning_effort")
				} else {
					model["reasoning_effort"] = effort
					if _, hasTimeout := opts["timeout"]; effort != "none" && !hasTimeout && number(model, "timeout_ms") == 180000 {
						delete(model, "timeout_ms")
					}
				}
			}
		}
		for option, field := range map[string]string{"cost-tier": "cost_tier", "max-turns": "max_turns", "max-parallel": "max_parallel", "max-tokens": "max_tokens", "timeout": "timeout_ms", "context-window": "context_window", "ctx": "context_window", "max-output": "max_output"} {
			if v, ok := opts[option]; ok {
				n, _ := strconv.Atoi(v)
				delete(model, field+"_origin")
				if (field == "context_window" || field == "max_output") && n <= 0 {
					delete(model, field)
				} else {
					model[field] = n
				}
			}
		}
		for option, field := range map[string]string{"price-in": "price_in_per_mtok", "price-out": "price_out_per_mtok", "price-cached": "price_cached_per_mtok"} {
			if v, ok := opts[option]; ok {
				if v == "" {
					delete(model, field)
				} else if n, err := strconv.ParseFloat(v, 64); err == nil && n >= 0 && n <= 1e12 && !math.IsInf(n, 0) && !math.IsNaN(n) {
					model[field] = n
				}
			}
		}
		for option, field := range map[string]string{"tools": "tools_enabled", "enabled": "enabled", "primary-only": "primary_only"} {
			if v, ok := opts[option]; ok {
				value := v == "on" || v == "true" || v == "1"
				// Full-dialog saves resend tools; preserve the independent respond
				// policy unless the operator actually changes tool availability.
				if option == "tools" && value != boolean(model, field, true) {
					model["inject_respond_tool"] = value
				}
				model[field] = value
			}
		}
		if injectRespond != nil {
			model["inject_respond_tool"] = *injectRespond
		}
		for _, field := range []string{"roles", "personas", "exec-roles"} {
			if v, ok := opts[field]; ok {
				model[strings.ReplaceAll(field, "-", "_")] = splitCSV(v)
			}
		}
		if key := opts["key"]; key != "" {
			if err := m.credential(ctx, req, name, key); err != nil {
				return nil, err
			}
			if strings.HasPrefix(key, "$") {
				model["api_key"] = key
			} else {
				delete(model, "api_key")
			}
		}
	}
	if str(model, "provider") == "codex" {
		model["provider"] = "chatgpt"
		if _, ok := opts["auth-type"]; !ok {
			model["auth_type"] = "codex-oauth"
		}
	}
	if opts["default"] == "true" {
		root["default_agent"] = name
	}
	if opts["delegate-default"] == "true" {
		root["default_delegate"] = name
	}
	if err := normalizeModel(model); err != nil {
		return nil, err
	}
	root["models"] = models
	if prepend := str(req.Arguments, "prepend_fallback"); prepend != "" {
		chain := []string{prepend}
		if old, ok := root["fallback_chain"].([]any); ok {
			for _, v := range old {
				if value, ok := v.(string); ok && value != prepend {
					chain = append(chain, value)
				}
			}
		}
		root["fallback_chain"] = chain
	}
	repairDefault(root)
	view := m.modelView(model)
	view["status"] = "ok"
	if (req.Operation == "model.roles" || req.Operation == "model.personas") && len(pos) == 1 && opts["reset"] != "true" {
		view["read_only"] = true
	}
	return view, nil
}
func modelView(model object) object {
	out := copyObject(model)
	for _, key := range []string{"api_key", "auth_cmd"} {
		delete(out, key)
	}
	if str(out, "provider") == "" {
		out["provider"] = "openai"
	}
	if str(out, "auth_type") == "" {
		out["auth_type"] = "bearer"
	}
	out["enabled"] = boolean(model, "enabled", true)
	out["tools_enabled"] = boolean(model, "tools_enabled", true)
	out["primary_only"] = boolean(model, "primary_only", false)
	out["delegate_available"] = boolean(out, "enabled", true) && !boolean(out, "primary_only", false)
	for key, value := range map[string]any{"max_parallel": 3, "max_turns": -1, "cost_tier": 0, "roles": defaultRoles, "personas": []string{}} {
		if _, ok := out[key]; !ok {
			out[key] = value
		}
	}
	out["catalog_provider"] = catalogProvider(out)
	out["model_ref"] = str(out, "catalog_provider") + ":" + str(out, "model")
	out["price_overridden"] = false
	for _, field := range []string{"in", "out", "cached"} {
		key := "price_" + field + "_per_mtok"
		_, declared := model[key]
		out["price_"+field+"_declared"] = declared
		if declared {
			out["price_overridden"] = true
			out["price_base_"+field+"_per_mtok"] = model[key]
		}
	}
	for _, field := range []string{"context_window", "max_output"} {
		n := number(model, field)
		out["effective_"+field] = n
		out[field+"_source"] = "unknown"
		if n > 0 {
			out[field+"_source"] = "declared"
			if origin := str(model, field+"_origin"); origin != "" {
				out[field+"_source"] = origin
			}
		}
	}
	return out
}

func errorKind(err error) string {
	message := err.Error()
	if strings.Contains(message, "not found") {
		return "not_found"
	}
	if strings.Contains(message, "attested") {
		return "permission_denied"
	}
	for _, term := range []string{"unavailable", "invalid provider/model configuration", "must be an array", "invalid saved provider", "duplicate saved provider", "configuration changed", "permission denied", "no such file"} {
		if strings.Contains(message, term) {
			return "unavailable"
		}
	}
	return "invalid_argument"
}
