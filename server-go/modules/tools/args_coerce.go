package tools

import (
	"encoding/json"
	"math"
	"strconv"
	"strings"
	"unicode"
)

type argAlias struct {
	alias     string
	canonical string
}

var argAliases = []argAlias{
	{"filepath", "path"},
	{"file_path", "path"},
	{"file", "path"},
	{"filename", "path"},
	{"file_name", "path"},
	{"dir", "path"},
	{"directory", "path"},
	{"cmd", "command"},
	{"q", "query"},
	{"max", "max_results"},
	{"cnt", "count"},
	{"num", "count"},
	{"msg", "message"},
}

var namedIntFields = []string{"offset", "limit", "count", "max_results"}

func deepCopyJSON(v any) any {
	switch x := v.(type) {
	case map[string]any:
		out := make(map[string]any, len(x))
		for k, val := range x {
			out[k] = deepCopyJSON(val)
		}
		return out
	case []any:
		out := make([]any, len(x))
		for i, val := range x {
			out[i] = deepCopyJSON(val)
		}
		return out
	default:
		return v
	}
}

func findKeyCI(m map[string]any, target string) (string, bool) {
	if _, ok := m[target]; ok {
		return target, true
	}
	for k := range m {
		if strings.EqualFold(k, target) {
			return k, true
		}
	}
	return "", false
}

func schemaDeclaresType(propSchema map[string]any, want string) bool {
	if propSchema == nil {
		return false
	}
	raw, ok := propSchema["type"]
	if !ok {
		return false
	}
	switch t := raw.(type) {
	case string:
		return t == want
	case []any:
		for _, item := range t {
			if s, ok := item.(string); ok && s == want {
				return true
			}
		}
	}
	return false
}

func parseStrictInt(s string) (int64, bool) {
	trimmed := strings.TrimSpace(s)
	if trimmed == "" {
		return 0, false
	}
	v, err := strconv.ParseInt(trimmed, 10, 64)
	if err != nil {
		return 0, false
	}
	return v, true
}

func parseStrictFloat(s string) (float64, bool) {
	trimmed := strings.TrimSpace(s)
	if trimmed == "" {
		return 0, false
	}
	v, err := strconv.ParseFloat(trimmed, 64)
	if err != nil || math.IsNaN(v) || math.IsInf(v, 0) {
		return 0, false
	}
	return v, true
}

func coerceStringTo(src any, targetType string) (any, bool) {
	s, ok := src.(string)
	if !ok {
		return nil, false
	}
	switch targetType {
	case "integer":
		if v, ok := parseStrictInt(s); ok {
			return float64(v), true
		}
	case "number":
		if v, ok := parseStrictFloat(s); ok {
			return v, true
		}
	case "boolean":
		if s == "true" || s == "1" {
			return true, true
		}
		if s == "false" || s == "0" {
			return false, true
		}
	}
	return nil, false
}

func coerceOne(val any, propSchema map[string]any) (any, bool) {
	if propSchema == nil {
		return nil, false
	}
	if schemaDeclaresType(propSchema, "integer") {
		if coerced, ok := coerceStringTo(val, "integer"); ok {
			return coerced, true
		}
	}
	if schemaDeclaresType(propSchema, "number") {
		if coerced, ok := coerceStringTo(val, "number"); ok {
			return coerced, true
		}
	}
	if schemaDeclaresType(propSchema, "boolean") {
		if coerced, ok := coerceStringTo(val, "boolean"); ok {
			return coerced, true
		}
	}
	if schemaDeclaresType(propSchema, "array") {
		if _, isArr := val.([]any); !isArr {
			var elem any
			coerced := false
			if items, ok := propSchema["items"].(map[string]any); ok {
				if itemType, ok := items["type"].(string); ok {
					elem, coerced = coerceStringTo(val, itemType)
				}
			}
			if !coerced {
				elem = deepCopyJSON(val)
			}
			return []any{elem}, true
		}
	}
	if schemaDeclaresType(propSchema, "object") {
		if s, ok := val.(string); ok {
			trimmed := strings.TrimLeftFunc(s, unicode.IsSpace)
			if strings.HasPrefix(trimmed, "{") {
				var parsed any
				if err := json.Unmarshal([]byte(trimmed), &parsed); err == nil && parsed != nil {
					return parsed, true
				}
			}
		}
	}
	return nil, false
}

// CoerceToolArgs performs best-effort schema-driven coercion of rawArgs against
// declaredSchema without mutating inputs.
func CoerceToolArgs(declaredSchema map[string]any, rawArgs any) any {
	out, _ := coerceToolArgsTracked(declaredSchema, rawArgs)
	return out
}

func coerceToolArgsTracked(declaredSchema map[string]any, rawArgs any) (any, bool) {
	if declaredSchema == nil {
		return deepCopyJSON(rawArgs), false
	}
	rawObj, ok := rawArgs.(map[string]any)
	if !ok || !schemaDeclaresType(declaredSchema, "object") {
		return deepCopyJSON(rawArgs), false
	}
	props, ok := declaredSchema["properties"].(map[string]any)
	if !ok {
		return deepCopyJSON(rawArgs), false
	}
	changed := false
	result := make(map[string]any, len(rawObj))
	for k, val := range rawObj {
		propSchema, _ := props[k].(map[string]any)
		if coerced, ok := coerceOne(val, propSchema); ok {
			result[k] = coerced
			changed = true
		} else {
			result[k] = deepCopyJSON(val)
		}
	}
	return result, changed
}

func applyAliases(args map[string]any, properties map[string]any) bool {
	changed := false
	for _, a := range argAliases {
		aliasKey, hasAlias := findKeyCI(args, a.alias)
		if !hasAlias {
			continue
		}
		if _, hasCanon := findKeyCI(args, a.canonical); hasCanon {
			continue
		}
		if properties != nil {
			if _, aliasDeclared := properties[a.alias]; aliasDeclared {
				continue
			}
			if _, canonDeclared := properties[a.canonical]; !canonDeclared {
				continue
			}
		}
		val := args[aliasKey]
		delete(args, aliasKey)
		args[a.canonical] = val
		changed = true
	}
	return changed
}

func coerceNamedIntFields(args map[string]any) bool {
	changed := false
	for _, name := range namedIntFields {
		key, ok := findKeyCI(args, name)
		if !ok {
			continue
		}
		s, ok := args[key].(string)
		if !ok || s == "" {
			continue
		}
		// Match C strtol(s, &end, 10) with *end == '\0' && s != end.
		leadingTrimmed := strings.TrimLeftFunc(s, unicode.IsSpace)
		if leadingTrimmed == "" {
			continue
		}
		if v, err := strconv.ParseInt(leadingTrimmed, 10, 64); err == nil {
			args[key] = float64(v)
			changed = true
		}
	}
	return changed
}

// CanonicalizeToolArgs applies parameter alias resolution, named integer field
// coercion, and schema-driven coercion in one idempotent pass.
func CanonicalizeToolArgs(declaredSchema map[string]any, rawArgs any) any {
	out, _ := canonicalizeToolArgsTracked(declaredSchema, rawArgs)
	return out
}

func canonicalizeToolArgsTracked(declaredSchema map[string]any, rawArgs any) (any, bool) {
	rawObj, ok := rawArgs.(map[string]any)
	if !ok {
		return deepCopyJSON(rawArgs), false
	}
	work, _ := deepCopyJSON(rawObj).(map[string]any)
	var props map[string]any
	if declaredSchema != nil {
		props, _ = declaredSchema["properties"].(map[string]any)
	}
	aliasChanged := applyAliases(work, props)
	intChanged := coerceNamedIntFields(work)
	out, coerceChanged := coerceToolArgsTracked(declaredSchema, work)
	return out, aliasChanged || intChanged || coerceChanged
}
