package engine

import (
	"encoding/json"
	"errors"
	"fmt"
	"sort"
	"strings"

	"github.com/RakuenSoftware/aimee/server-go/modules/workflows/wfe"
)

func stringSlice(value any) []string {
	raw, ok := value.([]any)
	if !ok {
		if s, ok := value.([]string); ok {
			return s
		}
		return nil
	}
	out := make([]string, 0, len(raw))
	for _, v := range raw {
		if s, ok := v.(string); ok && s != "" {
			out = append(out, s)
		}
	}
	return out
}
func paramString(node wfe.Node, key, fallback string) string {
	if v, ok := node.Params[key].(string); ok && v != "" {
		return v
	}
	return fallback
}
func paramInt(node wfe.Node, key string, fallback int) int {
	switch v := node.Params[key].(type) {
	case int:
		return v
	case uint64:
		return int(v)
	case float64:
		return int(v)
	}
	return fallback
}
func paramBool(node wfe.Node, key string) bool {
	switch value := node.Params[key].(type) {
	case bool:
		return value
	case string:
		return strings.EqualFold(value, "true")
	default:
		return false
	}
}
func inputText(req StepRequest, name string) string {
	if value, ok := req.Inputs[name]; ok {
		return string(value.Content)
	}
	return ""
}
func firstNonempty(value, fallback string) string {
	if value != "" {
		return value
	}
	return fallback
}

func validateStructured(kind string, doc []byte) error {
	var root map[string]any
	if err := json.Unmarshal(doc, &root); err != nil {
		return err
	}
	if root["schema_version"] != float64(1) {
		return errors.New("schema_version must be 1")
	}
	if kind == "intent" {
		if strings.TrimSpace(fmt.Sprint(root["summary"])) == "" {
			return errors.New("intent summary is required")
		}
		if len(stringSlice(root["acceptance_criteria"])) == 0 {
			return errors.New("intent acceptance criteria are required")
		}
		return nil
	}
	packets, ok := root["packets"].([]any)
	if !ok || len(packets) == 0 {
		return errors.New("packet plan requires at least one packet")
	}
	ids := make([]string, 0, len(packets))
	dependencies := make(map[string][]string, len(packets))
	for _, raw := range packets {
		packet, ok := raw.(map[string]any)
		if !ok {
			return errors.New("packet must be an object")
		}
		id, _ := packet["packet_id"].(string)
		if id == "" {
			return errors.New("packet_id is required")
		}
		ids = append(ids, id)
		if rawDependencies, exists := packet["dependencies"]; exists {
			values, valid := rawDependencies.([]any)
			if !valid {
				return fmt.Errorf("packet %s dependencies must be an array", id)
			}
			seen := make(map[string]bool, len(values))
			for _, rawDependency := range values {
				dependency, valid := rawDependency.(string)
				dependency = strings.TrimSpace(dependency)
				if !valid || dependency == "" {
					return fmt.Errorf("packet %s has an invalid dependency", id)
				}
				if seen[dependency] {
					return fmt.Errorf("packet %s repeats dependency %s", id, dependency)
				}
				seen[dependency] = true
				dependencies[id] = append(dependencies[id], dependency)
			}
		}
		if len(stringSlice(packet["acceptance_criteria"])) == 0 {
			return fmt.Errorf("packet %s needs acceptance criteria", id)
		}
	}
	sort.Strings(ids)
	for i := 1; i < len(ids); i++ {
		if ids[i] == ids[i-1] {
			return fmt.Errorf("duplicate packet_id %s", ids[i])
		}
	}
	known := make(map[string]bool, len(ids))
	for _, id := range ids {
		known[id] = true
	}
	for id, packetDependencies := range dependencies {
		for _, dependency := range packetDependencies {
			if dependency == id {
				return fmt.Errorf("packet %s cannot depend on itself", id)
			}
			if !known[dependency] {
				return fmt.Errorf("packet %s depends on unknown packet %s", id, dependency)
			}
		}
	}
	visiting := make(map[string]bool, len(ids))
	visited := make(map[string]bool, len(ids))
	var visit func(string) error
	visit = func(id string) error {
		if visiting[id] {
			return fmt.Errorf("packet dependency cycle includes %s", id)
		}
		if visited[id] {
			return nil
		}
		visiting[id] = true
		for _, dependency := range dependencies[id] {
			if err := visit(dependency); err != nil {
				return err
			}
		}
		visiting[id] = false
		visited[id] = true
		return nil
	}
	for _, id := range ids {
		if err := visit(id); err != nil {
			return err
		}
	}
	return nil
}

