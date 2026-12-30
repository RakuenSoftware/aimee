package delegates

// The roster file has had two spellings. `aimee model local` writes models.json
// with the entries under "models"; older installs have agents.json with them
// under "agents". NewRegistryExecutor prefers models.json, so reading only
// "agents" meant it chose the file it could not parse: registering a model the
// documented way produced "agent registry has no agents" and every delegation
// was refused, while a machine old enough to still have agents.json worked
// fine. That is why this is tested from the file down rather than on the struct.

import (
	"os"
	"path/filepath"
	"testing"
)

const oneModel = `{
  "default_agent": "qwen38",
  "models": [{"name":"qwen38","model":"default","enabled":true,
              "roles":["explain"],"max_parallel":1}]
}`

const oneAgent = `{
  "default_agent": "legacy",
  "agents": [{"name":"legacy","model":"default","enabled":1,
              "roles":["explain"],"max_parallel":1}]
}`

func TestRegistryReadsBothRosterSpellings(t *testing.T) {
	t.Parallel()
	for _, tc := range []struct {
		file string
		body string
		want string
	}{
		{"models.json", oneModel, "qwen38"},
		{"agents.json", oneAgent, "legacy"},
	} {
		t.Run(tc.file, func(t *testing.T) {
			home := t.TempDir()
			if err := os.WriteFile(filepath.Join(home, tc.file), []byte(tc.body), 0o600); err != nil {
				t.Fatal(err)
			}
			executor, err := NewRegistryExecutor(home)
			if err != nil {
				t.Fatalf("%s: %v -- a roster with one usable entry must load", tc.file, err)
			}
			registry, err := executor.load()
			if err != nil {
				t.Fatal(err)
			}
			got := registry.roster()
			if len(got) != 1 {
				t.Fatalf("%s: roster has %d entries, want 1", tc.file, len(got))
			}
			if got[0].Name != tc.want {
				t.Errorf("%s: entry = %q, want %q", tc.file, got[0].Name, tc.want)
			}
		})
	}
}

func TestRegistryReadsLegacyNumericBooleans(t *testing.T) {
	t.Parallel()
	for _, tc := range []struct {
		name      string
		enabled   string
		available string
		want      bool
	}{
		{name: "one is true", enabled: "1", available: "1", want: true},
		{name: "zero is false", enabled: "0", available: "0", want: false},
		{name: "booleans remain supported", enabled: "true", available: "true", want: true},
	} {
		t.Run(tc.name, func(t *testing.T) {
			home := t.TempDir()
			body := `{"agents":[{"name":"legacy","model":"default","roles":["explain"],` +
				`"enabled":` + tc.enabled + `,"delegate_available":` + tc.available + `}]}`
			if err := os.WriteFile(filepath.Join(home, "agents.json"), []byte(body), 0o600); err != nil {
				t.Fatal(err)
			}
			executor, err := NewRegistryExecutor(home)
			if err != nil {
				t.Fatalf("legacy registry did not load: %v", err)
			}
			entry := executor.registry.roster()[0]
			if got := enabled(entry); got != tc.want {
				t.Errorf("enabled=%v want %v", got, tc.want)
			}
			if got := available(entry); got != tc.want {
				t.Errorf("available=%v want %v", got, tc.want)
			}
		})
	}
}

func TestRegistryRejectsInvalidLegacyBoolean(t *testing.T) {
	t.Parallel()
	home := t.TempDir()
	body := `{"agents":[{"name":"legacy","model":"default","roles":["explain"],"enabled":2}]}`
	if err := os.WriteFile(filepath.Join(home, "agents.json"), []byte(body), 0o600); err != nil {
		t.Fatal(err)
	}
	if _, err := NewRegistryExecutor(home); err == nil {
		t.Fatal("invalid legacy boolean loaded successfully")
	}
}

// models.json wins when both are present: it is the file the C side writes now,
// so a stale agents.json left behind by an older install must not shadow it.
func TestModelsJSONWinsOverALegacyAgentsFile(t *testing.T) {
	t.Parallel()
	home := t.TempDir()
	if err := os.WriteFile(filepath.Join(home, "models.json"), []byte(oneModel), 0o600); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(home, "agents.json"), []byte(oneAgent), 0o600); err != nil {
		t.Fatal(err)
	}
	executor, err := NewRegistryExecutor(home)
	if err != nil {
		t.Fatal(err)
	}
	registry, err := executor.load()
	if err != nil {
		t.Fatal(err)
	}
	if got := registry.roster(); len(got) != 1 || got[0].Name != "qwen38" {
		t.Errorf("roster = %+v, want the models.json entry", got)
	}
}

func TestRegistryReadsArrayAndScalarRoutingCompetence(t *testing.T) {
	t.Parallel()
	home := t.TempDir()
	body := `{
  "default_agent": "codex",
  "models": [
    {
      "name": "codex",
      "model": "gpt-6.2-sol",
      "enabled": true,
      "roles": ["code", "review", "explain"],
      "routing_competence": []
    },
    {
      "name": "assessed",
      "model": "claude-sonnet",
      "enabled": true,
      "roles": ["code", "review", "explain"],
      "routing_competence": [
        {"role": "code", "score": 85, "minimum": 70, "eligible": true, "reason": "qualified"},
        {"role": "review", "score": 40, "minimum": 70, "eligible": false, "reason": "competence_below_threshold"}
      ]
    },
    {
      "name": "legacy-scalar",
      "model": "legacy-model",
      "enabled": true,
      "roles": ["code"],
      "routing_competence": 90
    }
  ]
}`
	if err := os.WriteFile(filepath.Join(home, "models.json"), []byte(body), 0o600); err != nil {
		t.Fatal(err)
	}
	executor, err := NewRegistryExecutor(home)
	if err != nil {
		t.Fatalf("models.json with array routing_competence failed to load: %v", err)
	}
	roster := executor.registry.roster()
	if len(roster) != 3 {
		t.Fatalf("roster length = %d, want 3", len(roster))
	}
	if got := roster[0].RoutingCompetence.scoreForRole("code"); got != 0 {
		t.Errorf("empty array scoreForRole(code) = %d, want 0", got)
	}
	if !eligible(roster[0], "code", "engineer") {
		t.Errorf("empty array should retain declared role eligibility")
	}
	if got := roster[1].RoutingCompetence.scoreForRole("code"); got != 85 {
		t.Errorf("assessed scoreForRole(code) = %d, want 85", got)
	}
	if !eligible(roster[1], "code", "engineer") {
		t.Errorf("assessed should be eligible for code")
	}
	if eligible(roster[1], "review", "engineer") {
		t.Errorf("assessed should be ineligible for review when routing_competence.eligible is false")
	}
	if !eligible(roster[1], "explain", "engineer") {
		t.Errorf("assessed should retain declared eligibility for roles without a contract")
	}
	if got := roster[2].RoutingCompetence.scoreForRole("code"); got != 90 {
		t.Errorf("legacy scalar scoreForRole(code) = %d, want 90", got)
	}
}

func TestRegistryRejectsInvalidRoutingCompetence(t *testing.T) {
	t.Parallel()
	home := t.TempDir()
	body := `{"models":[{"name":"bad","model":"m","roles":["code"],"routing_competence":"high"}]}`
	if err := os.WriteFile(filepath.Join(home, "models.json"), []byte(body), 0o600); err != nil {
		t.Fatal(err)
	}
	if _, err := NewRegistryExecutor(home); err == nil {
		t.Fatal("invalid routing_competence loaded successfully")
	}
}
