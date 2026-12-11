package executionpolicy

import (
	"encoding/json"
	"errors"
	"testing"

	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

func invoke(t *testing.T, handler ring.ModuleHandler, body map[string]any) response {
	t.Helper()
	wire, err := json.Marshal(body)
	if err != nil {
		t.Fatal(err)
	}
	result, status := handler(ring.ModuleInvocation{StageID: StageTool}, wire)
	if status != ring.ModuleStatusOK {
		t.Fatalf("status = %d", status)
	}
	var decision response
	if err := json.Unmarshal(result, &decision); err != nil {
		t.Fatal(err)
	}
	return decision
}

func base(tool string, arguments map[string]any) map[string]any {
	return map[string]any{
		"tool": tool, "side_effect": "filesystem",
		"arguments": arguments,
		"computer_use": map[string]any{
			"enabled": true, "default_navigation": "approve",
			"redact_sensitive_screenshots": true,
			"allowed_domains":              []string{"localhost", "*.example.com"},
		},
	}
}

func TestRequiredPolicyDecisions(t *testing.T) {
	t.Parallel()
	policy := &operatorPolicy{
		ForbiddenCommands: []string{"rm -rf"},
		ToolRules:         []toolRule{{PathPrefix: "/safe", AllowedTools: []string{"read_file"}}},
		ApprovalLevels:    map[string]string{"network": "block"},
	}
	handler := newHandler(func() (*operatorPolicy, error) { return policy, nil })

	tests := []struct {
		name    string
		body    map[string]any
		allowed bool
	}{
		{"ordinary action allowed", base("read_file", map[string]any{"path": "/safe/a.txt"}), true},
		{"forbidden command denied", base("bash", map[string]any{"command": "rm -rf build"}), false},
		{"path tool denied", base("write_file", map[string]any{"path": "/safe/a.txt"}), false},
		{"source discovery observed", base("bash", map[string]any{"command": "rg policy_check_tool"}), true},
		{"specific file search allowed", base("bash", map[string]any{"command": "rg needle src/file.c"}), true},
	}
	for _, test := range tests {
		t.Run(test.name, func(t *testing.T) {
			decision := invoke(t, handler, test.body)
			if decision.Allowed != test.allowed || decision.Reason == "" {
				t.Fatalf("decision = %+v, allowed want %v", decision, test.allowed)
			}
		})
	}
}

func TestComputerUsePolicy(t *testing.T) {
	t.Parallel()
	handler := newHandler(func() (*operatorPolicy, error) { return nil, nil })
	allowed := invoke(t, handler, base("computer-use:navigate",
		map[string]any{"url": "https://docs.example.com/page"}))
	if !allowed.Allowed {
		t.Fatalf("allowlisted navigation denied: %+v", allowed)
	}
	deniedBody := base("computer-use:navigate", map[string]any{"url": "https://outside.invalid"})
	denied := invoke(t, handler, deniedBody)
	if denied.Allowed {
		t.Fatalf("off-list navigation allowed: %+v", denied)
	}
	disabledBody := base("computer-use:click", map[string]any{"label": "button"})
	disabledBody["computer_use"].(map[string]any)["enabled"] = false
	if invoke(t, handler, disabledBody).Allowed {
		t.Fatal("disabled computer-use action allowed")
	}
}

func TestSourceDiscoveryParity(t *testing.T) {
	t.Parallel()
	tests := []struct {
		command string
		blocked bool
	}{
		{"rg foo; touch result", false},
		{"rg foo && printf done > result", false},
		{"rg foo | tee result", false},
		{"rg $(touch result)", false},
		{"find src -delete", false},
		{`find src -de"le"te`, false},
		{"find src -exec touch result", false},
		{"find src -fprint result", false},
		{"rg --pre=processor foo", false},
		{"grep", false},
		{"rg", false},
		{"ripgrep", false},
		{"grep -r foo src/", true},
		{"grep -rn TODO .", true},
		{"grep foo_func src/agent_policy.c", false},
		{"grep -n foo_func src/agent_policy.c", false},
		{"rg -n foo_func README.md", false},
		{"grep -R foo_func src/agent_policy.c", false},
		{"grep ERROR /var/log/syslog", false},
		{"grep -i fail /tmp/output.txt", false},
		{"grep pattern /etc/nginx/nginx.conf", false},
		{"rg policy_check_tool", true},
		{"rg -l foo_func src/", true},
		{"  rg pattern", true},
		{"rg \"foo.bar\" src/", true},
		{"rg \"Acceptance Criteria\" docs/proposals/pending", false},
		{"grep -R \"Proposal\" ./docs", false},
		{"rg pattern 'docs/proposals/pending'", false},
		{"rg token /home/user/docs/secret", true},
		{"ripgrep foo src/", true},
		{"find . -name '*.c'", true},
		{"find src -type f", true},
		{"find docs/proposals/pending -type f", false},
		{"find ./docs -name '*.md'", false},
		{"find /tmp -name '*.tmp' -delete", false},
		{"find /var/log -mtime -1", false},
		{"find /home/user/proj -name '*.c'", true},
		{"find /opt/src -name \"*.h\"", true},
		{"find /home -name '*.py'", true},
		{"cat src/agent_policy.c", false},
		{"cat README.md", false},
		{"ls src/", false},
		{"make -j4", false},
		{"git status", false},
		{"aimee index find foo", false},
		{"", false},
	}
	for _, test := range tests {
		t.Run(test.command, func(t *testing.T) {
			if got := sourceDiscovery(test.command); got != test.blocked {
				t.Fatalf("sourceDiscovery(%q) = %v, want %v", test.command, got, test.blocked)
			}
		})
	}
}

func TestPolicyLoadFailureAndMalformedInputFailClosed(t *testing.T) {
	t.Parallel()
	handler := newHandler(func() (*operatorPolicy, error) { return nil, errors.New("bad policy") })
	if invoke(t, handler, base("read_file", map[string]any{"path": "/x"})).Allowed {
		t.Fatal("unreadable policy allowed action")
	}
	if _, status := handler(ring.ModuleInvocation{StageID: StageTool}, []byte(`{"tool":"bash"}`)); status != ring.ModuleStatusInvalidRequest {
		t.Fatalf("malformed status = %d", status)
	}
	if _, status := handler(ring.ModuleInvocation{StageID: StageTool + 1}, []byte(`{}`)); status != ring.ModuleStatusInvalidRequest {
		t.Fatalf("wrong-stage status = %d", status)
	}
	if _, status := handler(ring.ModuleInvocation{StageID: StageTool}, []byte(`{"tool":"bash","arguments":{}} {}`)); status != ring.ModuleStatusInvalidRequest {
		t.Fatalf("trailing-json status = %d", status)
	}
	invalidArguments := base("read_file", map[string]any{"path": "/x"})
	invalidArguments["arguments"] = nil
	if invoke(t, newHandler(func() (*operatorPolicy, error) { return nil, nil }), invalidArguments).Allowed {
		t.Fatal("null arguments allowed action")
	}
}

func TestIncompleteSearchKeepsOperatorPolicy(t *testing.T) {
	t.Parallel()
	for _, command := range []string{"grep", "rg", "ripgrep"} {
		t.Run(command, func(t *testing.T) {
			handler := newHandler(func() (*operatorPolicy, error) { return nil, nil })
			if got := invoke(t, handler, base("bash", map[string]any{"command": command})); !got.Allowed {
				t.Fatal(got)
			}
			handler = newHandler(func() (*operatorPolicy, error) { return &operatorPolicy{ForbiddenCommands: []string{command}}, nil })
			if got := invoke(t, handler, base("bash", map[string]any{"command": command})); got.Allowed || got.Reason != "command matches forbidden pattern: "+command {
				t.Fatal(got)
			}
		})
	}
}

func TestDiscoveryObserveNeverOverridesBaseline(t *testing.T) {
	t.Parallel()
	for _, tool := range []string{"bash", "Bash", "terminal", "shell", "exec_command", "execute_command"} {
		for _, field := range []string{"command", "cmd"} {
			req := request{Tool: tool, Arguments: json.RawMessage(`{"` + field + `":"rg secret"}`)}
			observed := evaluate(req, nil)
			if !observed.Allowed || observed.Exploration == nil || observed.Exploration.Mode != "observe" {
				t.Fatalf("%s: %+v", tool, observed)
			}
			denied := evaluate(req, &operatorPolicy{ForbiddenCommands: []string{"secret"}})
			if denied.Allowed || denied.Reason != "command matches forbidden pattern: secret" {
				t.Fatalf("%s: %+v", tool, denied)
			}
		}
	}
}

func TestOwnedCategoriesUseOnePolicyAndPreserveOperatorLabel(t *testing.T) {
	t.Parallel()
	loads := 0
	policy := &operatorPolicy{ApprovalLevels: map[string]string{"network": "block", "custom_operator_label": "block"}}
	handler := newHandler(func() (*operatorPolicy, error) { loads++; return policy, nil })
	body := base("web_read", map[string]any{"url": "https://example.com"})
	body["side_effect"] = "read"
	body["policy_categories"] = []string{"read", "network", "external"}
	result := invoke(t, handler, body)
	if result.Allowed || result.Reason != "policy blocks network operations" || loads != 1 {
		t.Fatalf("network category bypass or multiple policy loads: %+v loads=%d", result, loads)
	}
	body["side_effect"] = "custom_operator_label"
	body["policy_categories"] = []string{"read", "filesystem"}
	if invoke(t, handler, body).Allowed {
		t.Fatal("custom operator label was lost")
	}
	body["side_effect"] = "read"
	if !invoke(t, handler, body).Allowed {
		t.Fatal("ordinary read success changed")
	}
	body["side_effect"] = ""
	if invoke(t, handler, body).Allowed {
		t.Fatal("owned categories lost the mandatory operator label")
	}
	body["side_effect"] = "read"
	for _, categories := range [][]string{{"read", "read"}, {"unknown"}} {
		body["policy_categories"] = categories
		if invoke(t, handler, body).Allowed {
			t.Fatalf("invalid categories permitted: %v", categories)
		}
	}
}
