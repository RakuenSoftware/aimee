package providers

import (
	"encoding/json"
	"errors"
	"sort"
	"strings"
)

func parseMetadata(data []byte) ([]object, error) {
	if len(data) > 32<<20 {
		return nil, errors.New("metadata exceeds 32 MiB")
	}
	var raw any
	if err := json.Unmarshal(data, &raw); err != nil {
		return nil, err
	}
	out := []object{}
	if root, ok := raw.(map[string]any); ok {
		if flat, ok := root["models"].([]any); ok {
			raw = flat
		} else {
			providers := make([]string, 0, len(root))
			for key := range root {
				providers = append(providers, key)
			}
			sort.Strings(providers)
			for _, provider := range providers {
				if vendor, id, ok := strings.Cut(provider, "/"); ok {
					if entry, ok := root[provider].(map[string]any); ok {
						v := object{"provider": vendor, "model": id}
						usable := false
						for input, output := range map[string]string{"contextWindow": "context_window", "maxTokens": "max_output", "inputCost": "cost_in_per_mtok", "outputCost": "cost_out_per_mtok", "cacheReadCost": "cost_cache_read_per_mtok"} {
							if value, exists := entry[input]; exists && number(entry, input) >= 0 {
								v[output] = value
								usable = usable || number(entry, input) > 0
							}
						}
						flags := 0
						for field, bit := range map[string]int{"tools": 2, "vision": 4, "pdf": 8} {
							if boolean(entry, field, false) {
								flags |= bit
							}
						}
						if usable || flags != 0 {
							v["flags_mask"] = flags
							v["deprecated"] = boolean(entry, "deprecated", false)
							finishCapability(v)
							out = append(out, v)
						}
					}
					continue
				}
				vendor, ok := root[provider].(map[string]any)
				if !ok {
					continue
				}
				models, ok := vendor["models"].(map[string]any)
				if !ok {
					continue
				}
				ids := make([]string, 0, len(models))
				for id := range models {
					ids = append(ids, id)
				}
				sort.Strings(ids)
				for _, id := range ids {
					entry, ok := models[id].(map[string]any)
					if !ok {
						continue
					}
					v := object{"provider": provider, "model": id, "display_name": str(entry, "name"), "open_weights": boolean(entry, "open_weights", false), "deprecated": boolean(entry, "deprecated", false), "knowledge_cutoff": str(entry, "knowledge")}
					if limits, ok := entry["limit"].(map[string]any); ok {
						v["context_window"], v["max_output"] = number(limits, "context"), number(limits, "output")
					}
					if cost, ok := entry["cost"].(map[string]any); ok {
						for input, output := range map[string]string{"input": "cost_in_per_mtok", "output": "cost_out_per_mtok", "cache_read": "cost_cache_read_per_mtok"} {
							if n, exists := cost[input]; exists {
								v[output] = n
							}
						}
						bands := map[int]object{}
						for _, tier := range rows(cost, "tiers") {
							spec, _ := tier["tier"].(map[string]any)
							size := int(number(spec, "size"))
							if str(spec, "type") != "context" || size <= 0 || size >= 2147483647 {
								continue
							}
							if _, ok := tier["input"]; !ok {
								continue
							}
							if _, ok := tier["output"]; !ok {
								continue
							}
							bands[size] = object{"above_tokens": size, "in_per_mtok": number(tier, "input"), "out_per_mtok": number(tier, "output"), "cache_read_per_mtok": number(tier, "cache_read")}
						}
						sizes := []int{}
						for size := range bands {
							sizes = append(sizes, size)
						}
						sort.Ints(sizes)
						outBands := []object{}
						for _, size := range sizes {
							outBands = append(outBands, bands[size])
						}
						v["price_bands"] = outBands
					}
					flags := 32
					if boolean(entry, "reasoning", false) {
						flags |= 1
					}
					if boolean(entry, "tool_call", false) {
						flags |= 2
					}
					if modalities, ok := entry["modalities"].(map[string]any); ok {
						if input, ok := modalities["input"].([]any); ok {
							for _, mod := range input {
								switch mod {
								case "image":
									flags |= 4
								case "pdf":
									flags |= 8
								case "audio":
									flags |= 16
								}
							}
						}
					}
					v["flags_mask"] = flags
					finishCapability(v)
					out = append(out, v)
				}
			}
			return out, nil
		}
	}
	flat, ok := raw.([]any)
	if !ok {
		return nil, errors.New("metadata must be a models array or provider catalog")
	}
	for _, item := range flat {
		v, ok := item.(map[string]any)
		if !ok {
			return nil, errors.New("invalid metadata record")
		}
		if str(v, "model") == "" {
			v["model"] = str(v, "model_id")
		}
		if str(v, "provider") == "" {
			provider, id, ok := strings.Cut(str(v, "id"), "/")
			if ok {
				v["provider"], v["model"] = provider, id
			}
		}
		if str(v, "provider") == "" || str(v, "model") == "" {
			return nil, errors.New("metadata provider and model required")
		}
		if _, ok := v["flags_mask"]; !ok {
			v["flags_mask"] = number(v, "flags")
		}
		for _, field := range []string{"open_weights", "deprecated"} {
			if _, ok := v[field].(bool); !ok {
				v[field] = number(v, field) != 0
			}
		}
		finishCapability(v)
		out = append(out, v)
	}
	return out, nil
}

func flag(name string) int {
	switch strings.ToLower(name) {
	case "reasoning":
		return 1
	case "tools", "tool":
		return 2
	case "vision", "image":
		return 4
	case "pdf":
		return 8
	case "audio":
		return 16
	case "streaming", "stream":
		return 32
	case "thinking_adaptive":
		return 64
	}
	return 0
}

func finishCapability(v object) {
	flags := int(number(v, "flags_mask"))
	names := []string{}
	for _, name := range []string{"reasoning", "tools", "vision", "pdf", "audio", "streaming", "thinking_adaptive"} {
		if flags&flag(name) != 0 {
			names = append(names, name)
		}
	}
	v["flags"], v["capabilities"] = strings.Join(names, ","), strings.Join(names, ",")
	modalities := "text"
	if flags&4 != 0 {
		modalities += ",image"
	}
	if flags&16 != 0 {
		modalities += ",audio"
	}
	v["modalities"] = modalities
}
