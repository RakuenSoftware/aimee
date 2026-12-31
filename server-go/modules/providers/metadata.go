package providers

import (
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"sync"
)

type windowRule struct {
	prefix string
	tokens int
}

type Metadata struct {
	mu              sync.RWMutex
	home            string
	loaded          bool
	entries         []object
	byKey           map[string]int
	byModelLower    map[string]int
	aliases, detect [][]string
	windows         []windowRule
}

func newMetadata(home string) *Metadata {
	m := &Metadata{home: home}
	var seed map[string][][]string
	_ = json.Unmarshal([]byte(metadataSeed), &seed)
	m.aliases, m.detect = seed["aliases"], seed["detect"]
	rawWindows := seed["windows"]
	m.windows = make([]windowRule, 0, len(rawWindows))
	for _, row := range rawWindows {
		if len(row) < 2 {
			continue
		}
		n, _ := strconv.Atoi(row[1])
		m.windows = append(m.windows, windowRule{prefix: strings.ToLower(row[0]), tokens: n})
	}
	return m
}
func (m *Metadata) detectProvider(id string) string {
	id = strings.ToLower(id)
	if id == "" {
		return ""
	}
	for _, row := range m.detect {
		if strings.HasPrefix(id, row[0]) {
			return row[1]
		}
	}
	for _, row := range m.detect {
		if len(row[0]) >= 4 && strings.Contains(id, row[0]) {
			return row[1]
		}
	}
	return "openai"
}
func (m *Metadata) alias(ref string) object {
	for _, row := range m.aliases {
		if strings.EqualFold(ref, row[0]) {
			return object{"provider": row[1], "model": row[2]}
		}
	}
	return nil
}
func metadataKey(p, id string) string { return strings.ToLower(p + ":" + id) }
func (m *Metadata) load() error {
	if m.loaded {
		return nil
	}
	cache := os.Getenv("XDG_CACHE_HOME")
	if cache == "" {
		home, _ := os.UserHomeDir()
		cache = filepath.Join(home, ".cache")
	}
	paths := []string{filepath.Join(cache, "aimee/models_dev.json"), os.Getenv("AIMEE_MODELS_DEV_SNAPSHOT"), "/usr/local/share/aimee/models_dev_snapshot.json", "data/models_dev_snapshot.json", "../data/models_dev_snapshot.json", "../../../../data/models_dev_snapshot.json"}
	var entries []object
	seen := map[string]bool{}
	snapshotLoaded := false
	for pi, path := range paths {
		if path == "" || pi > 0 && snapshotLoaded {
			continue
		}
		data, err := os.ReadFile(path)
		if errors.Is(err, os.ErrNotExist) {
			continue
		}
		if err != nil {
			return err
		}
		parsed, err := parseMetadata(data)
		if err != nil {
			return fmt.Errorf("invalid model metadata in %s: %w", path, err)
		}
		if len(parsed) > 0 {
			for _, entry := range parsed {
				key := metadataKey(str(entry, "provider"), str(entry, "model"))
				if !seen[key] {
					entries = append(entries, entry)
					seen[key] = true
				}
			}
			if pi > 0 {
				snapshotLoaded = true
			}
		}
	}
	for _, entry := range fallbackCapabilities {
		key := metadataKey(str(entry, "provider"), str(entry, "model"))
		if !seen[key] {
			v := copyObject(entry)
			finishCapability(v)
			entries = append(entries, v)
			seen[key] = true
		}
	}
	for _, entry := range entries {
		if metadataKey(str(entry, "provider"), str(entry, "model")) == "openai:gpt-4-turbo" {
			entry["deprecated"] = true
		}
	}
	byKey := map[string]int{}
	for i, row := range entries {
		byKey[metadataKey(str(row, "provider"), str(row, "model"))] = i
	}
	overrides := os.Getenv("AIMEE_MODEL_CAPABILITY_OVERRIDES")
	if overrides == "" {
		overrides = filepath.Join(m.home, "model_capability_overrides.json")
	}
	for _, path := range []string{filepath.Join(m.home, "model_overrides.json"), overrides} {
		data, err := os.ReadFile(path)
		if errors.Is(err, os.ErrNotExist) {
			continue
		}
		if err != nil {
			return err
		}
		parsed, err := parseMetadata(data)
		if err != nil {
			return err
		}
		for _, row := range parsed {
			row["metadata_source"] = "override"
			k := metadataKey(str(row, "provider"), str(row, "model"))
			if i, ok := byKey[k]; ok {
				entries[i] = row
			} else {
				byKey[k] = len(entries)
				entries = append(entries, row)
			}
		}
	}
	byModelLower := make(map[string]int, len(entries))
	for i, row := range entries {
		if number(row, "context_window") > 0 {
			low := strings.ToLower(str(row, "model"))
			if _, exists := byModelLower[low]; !exists {
				byModelLower[low] = i
			}
		}
	}
	m.entries, m.byKey, m.byModelLower, m.loaded = entries, byKey, byModelLower, true
	return nil
}
func (m *Metadata) contextWindow(id string) int {
	low := strings.ToLower(id)
	if idx, ok := m.byModelLower[low]; ok {
		return int(number(m.entries[idx], "context_window"))
	}
	for _, rule := range m.windows {
		if strings.HasPrefix(low, rule.prefix) {
			return rule.tokens
		}
	}
	return 0
}
func (m *Metadata) lookup(provider, id string) object {
	if id == "" {
		return nil
	}
	if provider == "" {
		if alias := m.alias(id); alias != nil {
			provider, id = str(alias, "provider"), str(alias, "model")
		} else {
			provider = m.detectProvider(id)
		}
	}
	if idx, ok := m.byKey[metadataKey(provider, id)]; ok {
		return copyObject(m.entries[idx])
	}
	for _, entry := range fallbackCapabilities {
		if metadataKey(str(entry, "provider"), str(entry, "model")) == metadataKey(provider, id) {
			out := copyObject(entry)
			finishCapability(out)
			return out
		}
	}
	semantic := id
	if i := strings.LastIndex(id, "/"); i >= 0 {
		semantic = id[i+1:]
	}
	semantic = strings.ToLower(semantic)
	effective := provider
	if effective == "openrouter" {
		effective = m.detectProvider(semantic)
	}
	flags := 0
	switch effective {
	case "anthropic":
		flags = 34
		if strings.HasPrefix(semantic, "claude-3") || strings.HasPrefix(semantic, "claude-opus-4") || strings.HasPrefix(semantic, "claude-sonnet-4") || strings.HasPrefix(semantic, "claude-haiku-4") {
			flags |= 12
		}
		if strings.Contains(semantic, "opus") || strings.Contains(semantic, "sonnet") {
			flags |= 1
		}
	case "openai":
		flags = 34
		if strings.HasPrefix(semantic, "gpt-4o") || strings.HasPrefix(semantic, "gpt-5") {
			flags |= 4
		}
		if strings.HasPrefix(semantic, "gpt-5") || strings.HasPrefix(semantic, "o1") || strings.HasPrefix(semantic, "o3") {
			flags |= 1
		}
	case "gemini", "google":
		flags = 46
		if strings.HasPrefix(semantic, "gemini-2.5") {
			flags |= 1
		}
	case "mistral":
		flags = 34
	case "minimax":
		flags = 35
	case "moonshotai", "moonshot":
		flags = 34
		if strings.HasPrefix(semantic, "kimi-k2") || strings.HasPrefix(semantic, "kimi-k3") {
			flags |= 1
		}
	}
	window := m.contextWindow(id)
	if window == 0 {
		window = m.contextWindow(semantic)
	}
	output := 8192
	if flags&1 != 0 {
		output = 32768
	}
	if window > 0 && output > window {
		output = window
	}
	v := object{"provider": provider, "model": id, "context_window": window, "max_output": output, "flags_mask": flags, "deprecated": strings.Contains(semantic, "deprecated") || metadataKey(provider, id) == "openai:gpt-4-turbo", "open_weights": false}
	finishCapability(v)
	return v
}
func (m *Metadata) request(operation string, a object) (object, error) {
	if operation == "metadata.refresh" {
		m.mu.Lock()
		m.loaded = false
		err := m.load()
		count := len(m.entries)
		m.mu.Unlock()
		if err != nil {
			return nil, err
		}
		return object{"status": "ok", "count": count, "message": "model metadata refreshed"}, nil
	}
	m.mu.RLock()
	if !m.loaded {
		m.mu.RUnlock()
		m.mu.Lock()
		err := m.load()
		m.mu.Unlock()
		if err != nil {
			return nil, err
		}
		m.mu.RLock()
	}
	defer m.mu.RUnlock()
	switch operation {
	case "metadata.published", "metadata.override":
		key := metadataKey(str(a, "provider"), str(a, "model"))
		var found object
		if idx, ok := m.byKey[key]; ok {
			entry := m.entries[idx]
			if operation != "metadata.override" || str(entry, "metadata_source") == "override" {
				found = copyObject(entry)
			}
		}
		return object{"status": "ok", "model": found}, nil
	case "metadata.context_window":
		id := str(a, "model")
		if idx, ok := m.byModelLower[strings.ToLower(id)]; ok {
			return object{"model": object{"context_window": m.entries[idx]["context_window"]}}, nil
		}
		return object{"model": object{"context_window": m.contextWindow(id)}}, nil
	case "metadata.list":
		required := flag(str(a, "capability"))
		if str(a, "capability") != "" && required == 0 {
			return nil, errors.New("unknown model capability")
		}
		required |= int(number(a, "required_flags"))
		out := []object{}
		limit := int(number(a, "limit"))
		if limit <= 0 {
			limit = 256
		}
		total := 0
		for _, row := range m.entries {
			if int(number(row, "flags_mask"))&required != required || boolean(a, "open_weights_only", false) && !boolean(row, "open_weights", false) {
				continue
			}
			total++
			if len(out) < limit {
				out = append(out, copyObject(row))
			}
		}
		return object{"status": "ok", "models": out, "count": total}, nil
	case "metadata.show", "metadata.max_output":
		provider, id := str(a, "provider"), str(a, "model")
		if ref := str(a, "name"); ref != "" {
			if alias := m.alias(ref); alias != nil {
				provider, id = str(alias, "provider"), str(alias, "model")
			} else if p, v, ok := strings.Cut(ref, ":"); ok {
				provider, id = p, v
			} else {
				id = ref
			}
		}
		if id == "" {
			if operation == "metadata.max_output" {
				return object{"status": "ok", "model": object{"max_output": 8192}}, nil
			}
			return nil, errors.New("model required")
		}
		return object{"status": "ok", "model": m.lookup(provider, id)}, nil
	default:
		return nil, fmt.Errorf("unknown metadata operation %q", operation)
	}
}

func (m *Manager) modelView(model object) object {
	out := modelView(model)
	reply, err := m.metadata.request("metadata.show", object{"provider": str(out, "catalog_provider"), "model": str(model, "model")})
	if err != nil {
		return out
	}
	cap, _ := reply["model"].(map[string]any)
	if cap == nil {
		return out
	}
	if label := str(cap, "display_name"); label != "" {
		out["model_display_name"] = label
	}
	for _, field := range []string{"context_window", "max_output"} {
		if number(model, field) <= 0 && number(cap, field) > 0 {
			out["effective_"+field] = number(cap, field)
			out[field+"_source"] = "resolved"
		}
	}
	for axis, source := range map[string]string{"in": "cost_in_per_mtok", "out": "cost_out_per_mtok", "cached": "cost_cache_read_per_mtok"} {
		if _, declared := model["price_"+axis+"_per_mtok"]; !declared {
			if price, ok := cap[source]; ok {
				out["price_base_"+axis+"_per_mtok"] = price
			}
		}
	}
	bands := rows(cap, "price_bands")
	for _, band := range bands {
		for axis, field := range map[string]string{"in": "in_per_mtok", "out": "out_per_mtok", "cached": "cache_read_per_mtok"} {
			if price, declared := model["price_"+axis+"_per_mtok"]; declared {
				band[field] = price
			}
		}
		band["cached_per_mtok"] = band["cache_read_per_mtok"]
	}
	if len(bands) > 0 {
		out["price_bands"] = bands
	}
	return out
}
