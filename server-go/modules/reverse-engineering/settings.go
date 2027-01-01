package reverseengineering

import (
	"fmt"
	"os"
	"sort"
	"strconv"
	"sync"
)

// SettingKey identifies one curated runtime analysis or delivery budget.
type SettingKey string

const (
	SettingDeliveryBudgetBytes SettingKey = "delivery_budget_bytes"
	SettingMaxFileBytes        SettingKey = "max_file_bytes"
	SettingMaxEntries          SettingKey = "max_entries"
	SettingMaxStrings          SettingKey = "max_strings"
	SettingMaxArchiveEntries   SettingKey = "max_archive_entries"
	SettingMaxInflateBytes     SettingKey = "max_inflate_bytes"
	SettingMaxInflateRatio     SettingKey = "max_inflate_ratio"
	SettingBackendTimeoutMS    SettingKey = "backend_timeout_ms"
	SettingMaxBackendOutput    SettingKey = "max_backend_output_bytes"
)

// SettingSpec declares immutable metadata and bounds for one setting.
type SettingSpec struct {
	Key        SettingKey `json:"setting"`
	EnvSeed    string     `json:"env_seed"`
	Unit       string     `json:"unit"`
	Default    int64      `json:"default_value"`
	Minimum    int64      `json:"minimum"`
	Maximum    int64      `json:"maximum"`
	Kind       string     `json:"kind"` // "delivery" | "admission"
	Operations []string   `json:"operations"`
}

// SettingSnapshot is the inspected state of one setting.
type SettingSnapshot struct {
	SettingSpec
	Value       int64  `json:"value"`
	LaunchValue int64  `json:"launch_value"`
	Source      string `json:"source"` // "default" | "launch" | "runtime"
}

// SettingChange is one atomic operation in re.settings update.
type SettingChange struct {
	Setting SettingKey `json:"setting"`
	Action  string     `json:"action"` // "set" | "reset"
	Value   *int64     `json:"value,omitempty"`
}

var settingSpecs = map[SettingKey]SettingSpec{
	SettingDeliveryBudgetBytes: {
		Key:        SettingDeliveryBudgetBytes,
		EnvSeed:    "AIMEE_RE_DELIVERY_BUDGET_BYTES",
		Unit:       "bytes",
		Default:    32 * 1024,
		Minimum:    1024,
		Maximum:    16 * 1024 * 1024,
		Kind:       "delivery",
		Operations: []string{"re.inspect", "re.binary", "re.hardening", "re.imports", "re.exports", "re.strings", "re.go_binary", "re.archive", "re.model_artifact", "re.compare", "re.disassemble"},
	},
	SettingMaxFileBytes: {
		Key:        SettingMaxFileBytes,
		EnvSeed:    "AIMEE_RE_MAX_FILE_BYTES",
		Unit:       "bytes",
		Default:    64 * 1024 * 1024,
		Minimum:    64,
		Maximum:    512 * 1024 * 1024,
		Kind:       "admission",
		Operations: []string{"re.inspect", "re.binary", "re.hardening", "re.imports", "re.exports", "re.strings", "re.go_binary", "re.archive", "re.model_artifact"},
	},
	SettingMaxEntries: {
		Key:        SettingMaxEntries,
		EnvSeed:    "AIMEE_RE_MAX_ENTRIES",
		Unit:       "entries",
		Default:    65536,
		Minimum:    1,
		Maximum:    1048576,
		Kind:       "admission",
		Operations: []string{"re.binary", "re.imports", "re.exports"},
	},
	SettingMaxStrings: {
		Key:        SettingMaxStrings,
		EnvSeed:    "AIMEE_RE_MAX_STRINGS",
		Unit:       "entries",
		Default:    4096,
		Minimum:    1,
		Maximum:    262144,
		Kind:       "admission",
		Operations: []string{"re.strings"},
	},
	SettingMaxArchiveEntries: {
		Key:        SettingMaxArchiveEntries,
		EnvSeed:    "AIMEE_RE_MAX_ARCHIVE_ENTRIES",
		Unit:       "entries",
		Default:    16384,
		Minimum:    1,
		Maximum:    262144,
		Kind:       "admission",
		Operations: []string{"re.archive"},
	},
	SettingMaxInflateBytes: {
		Key:        SettingMaxInflateBytes,
		EnvSeed:    "AIMEE_RE_MAX_INFLATE_BYTES",
		Unit:       "bytes",
		Default:    64 * 1024 * 1024,
		Minimum:    1024,
		Maximum:    512 * 1024 * 1024,
		Kind:       "admission",
		Operations: []string{"re.archive"},
	},
	SettingMaxInflateRatio: {
		Key:        SettingMaxInflateRatio,
		EnvSeed:    "AIMEE_RE_MAX_INFLATE_RATIO",
		Unit:       "ratio",
		Default:    64,
		Minimum:    1,
		Maximum:    1024,
		Kind:       "admission",
		Operations: []string{"re.archive"},
	},
	SettingBackendTimeoutMS: {
		Key:        SettingBackendTimeoutMS,
		EnvSeed:    "AIMEE_RE_BACKEND_TIMEOUT_MS",
		Unit:       "milliseconds",
		Default:    30000,
		Minimum:    100,
		Maximum:    300000,
		Kind:       "admission",
		Operations: []string{"re.disassemble"},
	},
	SettingMaxBackendOutput: {
		Key:        SettingMaxBackendOutput,
		EnvSeed:    "AIMEE_RE_MAX_BACKEND_OUTPUT_BYTES",
		Unit:       "bytes",
		Default:    4 * 1024 * 1024,
		Minimum:    4096,
		Maximum:    64 * 1024 * 1024,
		Kind:       "admission",
		Operations: []string{"re.disassemble"},
	},
}

// Settings holds runtime-adjustable analysis budgets with compare-and-set
// revision tracking. Writes apply atomically or change nothing.
type Settings struct {
	mu       sync.RWMutex
	revision uint64
	launch   map[SettingKey]int64
	launchOk map[SettingKey]bool
	runtime  map[SettingKey]int64
}

func NewSettingsFromEnv() *Settings {
	s := &Settings{
		revision: 1,
		launch:   make(map[SettingKey]int64, len(settingSpecs)),
		launchOk: make(map[SettingKey]bool, len(settingSpecs)),
		runtime:  make(map[SettingKey]int64),
	}
	for key, spec := range settingSpecs {
		s.launch[key] = spec.Default
		raw := os.Getenv(spec.EnvSeed)
		if raw == "" {
			continue
		}
		if parsed, err := strconv.ParseInt(raw, 10, 64); err == nil && parsed >= spec.Minimum && parsed <= spec.Maximum {
			s.launch[key] = parsed
			s.launchOk[key] = true
		}
	}
	return s
}

func (s *Settings) Effective(key SettingKey) (int64, string, SettingSpec) {
	s.mu.RLock()
	defer s.mu.RUnlock()
	spec := settingSpecs[key]
	if v, ok := s.runtime[key]; ok {
		return v, "runtime", spec
	}
	if s.launchOk[key] {
		return s.launch[key], "launch", spec
	}
	return spec.Default, "default", spec
}

// ResolveInt64 enforces precedence: explicit per-call arg > runtime override > launch seed > default.
func (s *Settings) ResolveInt64(op, paramName string, key SettingKey, explicit *int64) (int64, string, SettingSpec, *ErrorDetail) {
	val, src, spec := s.Effective(key)
	if explicit == nil {
		return val, src, spec, nil
	}
	if *explicit < spec.Minimum || *explicit > spec.Maximum {
		return 0, "", spec, invalidRequestError(
			op,
			paramName,
			fmt.Sprintf("%s must be between %d and %d %s (got %d)", paramName, spec.Minimum, spec.Maximum, spec.Unit, *explicit),
			fmt.Sprintf("Pass %s within [%d, %d].", paramName, spec.Minimum, spec.Maximum),
		)
	}
	return *explicit, "request", spec, nil
}

func (s *Settings) Snapshot() (uint64, []SettingSnapshot) {
	s.mu.RLock()
	defer s.mu.RUnlock()
	keys := make([]SettingKey, 0, len(settingSpecs))
	for k := range settingSpecs {
		keys = append(keys, k)
	}
	sort.Slice(keys, func(i, j int) bool { return keys[i] < keys[j] })
	out := make([]SettingSnapshot, 0, len(keys))
	for _, k := range keys {
		spec := settingSpecs[k]
		val := spec.Default
		src := "default"
		if s.launchOk[k] {
			val = s.launch[k]
			src = "launch"
		}
		if rv, ok := s.runtime[k]; ok {
			val = rv
			src = "runtime"
		}
		out = append(out, SettingSnapshot{
			SettingSpec: spec,
			Value:       val,
			LaunchValue: s.launch[k],
			Source:      src,
		})
	}
	return s.revision, out
}

// Apply validates every change before mutating any state.
func (s *Settings) Apply(expectedRevision *uint64, changes []SettingChange) (uint64, bool, *ErrorDetail) {
	s.mu.Lock()
	defer s.mu.Unlock()
	if expectedRevision != nil && *expectedRevision != s.revision {
		return s.revision, false, &ErrorDetail{
			Category:    CategoryConflict,
			Code:        "revision_conflict",
			Operation:   "re.settings",
			Message:     fmt.Sprintf("expected settings revision %d, current revision is %d", *expectedRevision, s.revision),
			RetryClass:  ChangeFirst,
			Remediation: "Call re.settings with action=inspect to read the current revision, then retry with the updated expected_revision.",
		}
	}
	if len(changes) == 0 {
		return s.revision, false, invalidRequestError(
			"re.settings",
			"changes",
			"update requires at least one setting change",
			"Provide a non-empty changes array naming exact setting IDs and action set|reset.",
		)
	}
	seen := make(map[SettingKey]bool, len(changes))
	nextRuntime := make(map[SettingKey]int64, len(s.runtime)+len(changes))
	for k, v := range s.runtime {
		nextRuntime[k] = v
	}
	changed := false
	for i, ch := range changes {
		spec, ok := settingSpecs[ch.Setting]
		if !ok {
			return s.revision, false, invalidRequestError(
				"re.settings",
				fmt.Sprintf("changes[%d].setting", i),
				fmt.Sprintf("unknown setting %q", ch.Setting),
				"Call re.settings with action=inspect to list valid setting IDs.",
			)
		}
		if seen[ch.Setting] {
			return s.revision, false, invalidRequestError(
				"re.settings",
				fmt.Sprintf("changes[%d].setting", i),
				fmt.Sprintf("duplicate setting %q in atomic batch", ch.Setting),
				"Specify each setting at most once per re.settings update call.",
			)
		}
		seen[ch.Setting] = true
		switch ch.Action {
		case "set":
			if ch.Value == nil {
				return s.revision, false, invalidRequestError(
					"re.settings",
					fmt.Sprintf("changes[%d].value", i),
					fmt.Sprintf("setting %q with action=set requires an integer value", ch.Setting),
					fmt.Sprintf("Provide value between %d and %d.", spec.Minimum, spec.Maximum),
				)
			}
			if *ch.Value < spec.Minimum || *ch.Value > spec.Maximum {
				return s.revision, false, invalidRequestError(
					"re.settings",
					fmt.Sprintf("changes[%d].value", i),
					fmt.Sprintf("%s=%d is outside allowed range [%d, %d]", ch.Setting, *ch.Value, spec.Minimum, spec.Maximum),
					fmt.Sprintf("Provide a value between %d and %d %s.", spec.Minimum, spec.Maximum, spec.Unit),
				)
			}
			prev, had := nextRuntime[ch.Setting]
			if !had || prev != *ch.Value {
				nextRuntime[ch.Setting] = *ch.Value
				changed = true
			}
		case "reset":
			if _, had := nextRuntime[ch.Setting]; had {
				delete(nextRuntime, ch.Setting)
				changed = true
			}
		default:
			return s.revision, false, invalidRequestError(
				"re.settings",
				fmt.Sprintf("changes[%d].action", i),
				fmt.Sprintf("unsupported action %q; accepted actions are set and reset", ch.Action),
				"Use action \"set\" (with value) or \"reset\".",
			)
		}
	}
	if changed {
		s.runtime = nextRuntime
		s.revision++
	}
	return s.revision, changed, nil
}
