package tools

import "strings"

const (
	rewriteStripBareObject      = 1 << 0
	rewriteUnwrapSingleOneOf    = 1 << 1
	rewriteStripFormat          = 1 << 2
	rewriteStripXVendor         = 1 << 3
	rewriteStripAdditionalProps = 1 << 4
)

func schemaRewritesForProvider(provider string) int {
	llamaSet := rewriteStripBareObject | rewriteUnwrapSingleOneOf | rewriteStripFormat | rewriteStripXVendor
	switch provider {
	case "llama_native", "llama-eval":
		return llamaSet
	case "ollama":
		return llamaSet | rewriteStripAdditionalProps
	default:
		return 0
	}
}

func isBareObject(obj map[string]any) bool {
	typ, ok := obj["type"].(string)
	if !ok || typ != "object" {
		return false
	}
	_, hasProps := obj["properties"]
	return !hasProps
}

func applyRootStrips(obj map[string]any, rewrites int) {
	if rewrites&rewriteStripAdditionalProps != 0 {
		delete(obj, "additionalProperties")
	}
	if rewrites&rewriteStripFormat != 0 {
		delete(obj, "format")
	}
	if rewrites&rewriteStripXVendor != 0 {
		for k := range obj {
			if strings.HasPrefix(k, "x-") {
				delete(obj, k)
			}
		}
	}
}

func unwrapSingleOneOf(obj map[string]any) {
	for _, key := range []string{"oneOf", "anyOf"} {
		list, ok := obj[key].([]any)
		if !ok || len(list) != 1 {
			continue
		}
		only := list[0]
		delete(obj, key)
		if child, ok := only.(map[string]any); ok {
			for k, v := range child {
				obj[k] = v
			}
		}
	}
}

func walkSanitize(node any, rewrites int) any {
	switch v := node.(type) {
	case map[string]any:
		if rewrites&rewriteStripBareObject != 0 && isBareObject(v) {
			return map[string]any{}
		}
		applyRootStrips(v, rewrites)
		if rewrites&rewriteUnwrapSingleOneOf != 0 {
			unwrapSingleOneOf(v)
		}
		for k, child := range v {
			v[k] = walkSanitize(child, rewrites)
		}
		return v
	case []any:
		for i, child := range v {
			v[i] = walkSanitize(child, rewrites)
		}
		return v
	default:
		return node
	}
}

// SanitizeToolSchema applies provider-specific tool schema rewrites matching
// src/modules/tools/tool_schema_sanitizer.c. Mutates and returns schema.
func SanitizeToolSchema(provider string, schema any) any {
	if schema == nil {
		return nil
	}
	if provider == "anthropic" {
		if obj, ok := schema.(map[string]any); ok {
			if params, exists := obj["parameters"]; exists {
				delete(obj, "parameters")
				obj["input_schema"] = params
			}
		}
		return schema
	}
	rewrites := schemaRewritesForProvider(provider)
	if rewrites == 0 {
		return schema
	}
	if obj, ok := schema.(map[string]any); ok {
		for k, child := range obj {
			obj[k] = walkSanitize(child, rewrites)
		}
		applyRootStrips(obj, rewrites)
		if rewrites&rewriteUnwrapSingleOneOf != 0 {
			unwrapSingleOneOf(obj)
		}
		return obj
	}
	return walkSanitize(schema, rewrites)
}
