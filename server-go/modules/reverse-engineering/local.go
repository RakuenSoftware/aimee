package reverseengineering

import (
	"context"
	"encoding/json"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"strings"

	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

// NewBackendAutoLocal resolves an explicitly configured backend via env first,
// then probes PATH for read-only static disassemblers (rizin, r2, objdump,
// llvm-objdump) so local thin-client RE works out of the box.
func NewBackendAutoLocal() ExternalBackend {
	if b := NewBackendFromEnv(); b != nil {
		return b
	}
	candidates := []struct {
		bin  string
		kind string
	}{
		{"rizin", "rizin"},
		{"r2", "rizin"},
		{"objdump", "objdump"},
		{"llvm-objdump", "objdump"},
		{"llvm-mc", "objdump"},
	}
	for _, c := range candidates {
		if resolved, err := exec.LookPath(c.bin); err == nil && resolved != "" {
			return &StaticExecBackend{Kind: c.kind, Bin: resolved}
		}
	}
	return nil
}

// DefaultLocalStatePath returns the per-user ledger/settings file used when
// reverse-engineering commands execute locally via the thin client.
func DefaultLocalStatePath() string {
	if p := strings.TrimSpace(os.Getenv("AIMEE_RE_LOCAL_STATE")); p != "" {
		return p
	}
	if home := strings.TrimSpace(os.Getenv("AIMEE_HOME")); home != "" {
		return filepath.Join(home, "re-ledger.json")
	}
	if xdg := strings.TrimSpace(os.Getenv("XDG_CONFIG_HOME")); xdg != "" {
		return filepath.Join(xdg, "aimee", "re-ledger.json")
	}
	if home, err := os.UserHomeDir(); err == nil && home != "" {
		return filepath.Join(home, ".config", "aimee", "re-ledger.json")
	}
	return ""
}

type localPersistedState struct {
	Version          int                  `json:"version"`
	Records          []*Evidence          `json:"records,omitempty"`
	Unknowns         []*UnknownEntry      `json:"unknowns,omitempty"`
	NextUnknown      uint64               `json:"next_unknown,omitempty"`
	SettingsRevision uint64               `json:"settings_revision,omitempty"`
	SettingsRuntime  map[SettingKey]int64 `json:"settings_runtime,omitempty"`
}

func (m *Module) loadLocalState(path string) {
	if path == "" {
		return
	}
	raw, err := os.ReadFile(path)
	if err != nil || len(raw) == 0 {
		return
	}
	var st localPersistedState
	if err := json.Unmarshal(raw, &st); err != nil {
		return
	}
	m.ledger.mu.Lock()
	for _, ev := range st.Records {
		if ev == nil || ev.EvidenceID == "" {
			continue
		}
		if _, dup := m.ledger.records[ev.EvidenceID]; dup {
			continue
		}
		full, merr := json.Marshal(ev)
		if merr != nil {
			continue
		}
		ev.RawBytes = len(full)
		if m.ledger.usedBytes+int64(len(full)) > m.ledger.maxBytes {
			break
		}
		m.ledger.records[ev.EvidenceID] = ev
		m.ledger.order = append(m.ledger.order, ev.EvidenceID)
		m.ledger.usedBytes += int64(len(full))
	}
	for _, u := range st.Unknowns {
		if u == nil || u.ID == "" {
			continue
		}
		if _, dup := m.ledger.unknowns[u.ID]; dup {
			continue
		}
		m.ledger.unknowns[u.ID] = u
		m.ledger.unknownOrder = append(m.ledger.unknownOrder, u.ID)
	}
	if st.NextUnknown > m.ledger.nextUnknown {
		m.ledger.nextUnknown = st.NextUnknown
	}
	m.ledger.mu.Unlock()

	if st.SettingsRevision > 0 || len(st.SettingsRuntime) > 0 {
		m.settings.mu.Lock()
		if st.SettingsRevision > m.settings.revision {
			m.settings.revision = st.SettingsRevision
		}
		for k, v := range st.SettingsRuntime {
			if spec, ok := settingSpecs[k]; ok && v >= spec.Minimum && v <= spec.Maximum {
				m.settings.runtime[k] = v
			}
		}
		m.settings.mu.Unlock()
	}
}

func (m *Module) saveLocalState(path string) error {
	if path == "" {
		return nil
	}
	dir := filepath.Dir(path)
	if err := os.MkdirAll(dir, 0o700); err != nil {
		return err
	}
	st := localPersistedState{Version: 1}
	m.ledger.mu.RLock()
	st.Records = make([]*Evidence, 0, len(m.ledger.order))
	for _, id := range m.ledger.order {
		if ev := m.ledger.records[id]; ev != nil {
			st.Records = append(st.Records, ev)
		}
	}
	st.Unknowns = make([]*UnknownEntry, 0, len(m.ledger.unknownOrder))
	for _, id := range m.ledger.unknownOrder {
		if u := m.ledger.unknowns[id]; u != nil {
			st.Unknowns = append(st.Unknowns, u)
		}
	}
	st.NextUnknown = m.ledger.nextUnknown
	m.ledger.mu.RUnlock()

	m.settings.mu.RLock()
	st.SettingsRevision = m.settings.revision
	if len(m.settings.runtime) > 0 {
		st.SettingsRuntime = make(map[SettingKey]int64, len(m.settings.runtime))
		for k, v := range m.settings.runtime {
			st.SettingsRuntime[k] = v
		}
	}
	m.settings.mu.RUnlock()

	data, err := json.Marshal(st)
	if err != nil {
		return err
	}
	tmp, err := os.CreateTemp(dir, ".re-ledger-*.tmp")
	if err != nil {
		return err
	}
	tmpPath := tmp.Name()
	if _, err := tmp.Write(data); err != nil {
		tmp.Close()
		os.Remove(tmpPath)
		return err
	}
	if err := tmp.Chmod(0o600); err != nil {
		tmp.Close()
		os.Remove(tmpPath)
		return err
	}
	if err := tmp.Close(); err != nil {
		os.Remove(tmpPath)
		return err
	}
	return os.Rename(tmpPath, path)
}

// RunLocal executes one reverse-engineering verb directly against the local
// filesystem (no network or server round-trip), persisting the Evidence ledger,
// Unknowns, and runtime Settings in statePath across CLI/MCP invocations.
func RunLocal(ctx context.Context, verb string, rawArgs json.RawMessage, statePath string) (json.RawMessage, error) {
	verb = strings.TrimSpace(strings.TrimPrefix(verb, "re."))
	if verb == "" {
		return nil, fmt.Errorf("missing reverse-engineering verb")
	}
	if statePath == "" {
		statePath = DefaultLocalStatePath()
	}
	m := NewModule(WithBackend(NewBackendAutoLocal()))
	m.loadLocalState(statePath)
	inv := ring.ModuleInvocation{}
	if ctx != nil && ctx.Err() != nil {
		return cancelledError("re." + verb).MarshalEnvelope(), nil
	}
	out := m.dispatchCommand(inv, verb, rawArgs)
	_ = m.saveLocalState(statePath)
	return out, nil
}
