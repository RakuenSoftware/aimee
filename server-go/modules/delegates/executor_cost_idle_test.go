package delegates

import (
	"encoding/json"
	"os"
	"path/filepath"
	"testing"

	delegatecontract "github.com/RakuenSoftware/aimee/server-go/delegate"
)

func intPtr(v int) *int { return &v }

func TestSelectAgentPrefersCheapSecondaryOverDefaultPrimary(t *testing.T) {
	reg := agentRegistry{
		DefaultAgent: "opus-primary",
		Models: []agentEntry{
			{
				Name: "opus-primary", Model: "claude-opus", CLIKind: "claude", CLICmd: "/bin/true",
				Roles: []string{"code", "review"}, CostTier: intPtr(3),
				PriceInPerMtok: 15.0, PriceOutPerMtok: 75.0,
				RoutingCompetence: routingCompetence{Entries: []routingCompetenceEntry{
					{Role: "code", Score: 95, Minimum: 70, Eligible: true, Reason: "qualified"},
				}},
			},
			{
				Name: "haiku-cheap", Model: "claude-haiku", CLIKind: "claude", CLICmd: "/bin/true",
				Roles: []string{"code", "review"}, CostTier: intPtr(1),
				PriceInPerMtok: 0.8, PriceOutPerMtok: 4.0,
				RoutingCompetence: routingCompetence{Entries: []routingCompetenceEntry{
					{Role: "code", Score: 70, Minimum: 70, Eligible: true, Reason: "qualified"},
				}},
				MaxScope: "bounded",
			},
			{
				Name: "local-qwen", Model: "qwen3-coder", CLIKind: "codex", CLICmd: "/bin/true",
				Roles: []string{"code", "review"}, CostTier: intPtr(0), Local: true,
				RoutingCompetence: routingCompetence{Scalar: 65}, MaxScope: "bounded",
			},
		},
	}

	got, err := selectAgentWithOptions(reg, "", "code", "engineer", "bounded", false, false)
	if err != nil {
		t.Fatalf("select bounded cheap: %v", err)
	}
	if got.Name != "local-qwen" {
		t.Fatalf("got %q, want local-qwen (tier 0 local)", got.Name)
	}

	gotWhole, err := selectAgentWithOptions(reg, "", "code", "engineer", "whole_task", false, false)
	if err != nil {
		t.Fatalf("select whole_task: %v", err)
	}
	if gotWhole.Name != "opus-primary" {
		t.Fatalf("got %q, want opus-primary (only whole_task eligible)", gotWhole.Name)
	}

	gotPremium, err := selectAgentWithOptions(reg, "", "code", "engineer", "bounded", true, false)
	if err != nil {
		t.Fatalf("select premium: %v", err)
	}
	if gotPremium.Name != "opus-primary" {
		t.Fatalf("got %q, want opus-primary (highest competence)", gotPremium.Name)
	}
}

func TestPlanGroupPrefersCheaperSecondarySeats(t *testing.T) {
	home := t.TempDir()
	registry := map[string]any{
		"default_agent": "expensive-a",
		"models": []map[string]any{
			{"name": "expensive-a", "model": "opus", "provider": "anthropic", "cli_kind": "claude", "cli_cmd": "/bin/true", "roles": []string{"review"}, "cost_tier": 3, "price_in_per_mtok": 15.0, "price_out_per_mtok": 75.0},
			{"name": "cheap-a", "model": "haiku", "provider": "anthropic", "cli_kind": "claude", "cli_cmd": "/bin/true", "roles": []string{"review"}, "cost_tier": 1, "price_in_per_mtok": 0.8, "price_out_per_mtok": 4.0},
			{"name": "cheap-b", "model": "mini", "provider": "openai", "cli_kind": "codex", "cli_cmd": "/bin/true", "roles": []string{"review"}, "cost_tier": 1, "price_in_per_mtok": 0.3, "price_out_per_mtok": 1.2},
		},
	}
	raw, _ := json.Marshal(registry)
	if err := os.WriteFile(filepath.Join(home, "models.json"), raw, 0o600); err != nil {
		t.Fatal(err)
	}
	exec, err := NewRegistryExecutor(home)
	if err != nil {
		t.Fatal(err)
	}
	models, err := exec.PlanGroup(t.Context(), []delegatecontract.GroupPlanSeat{
		{Role: "review", Persona: "security"},
		{Role: "review", Persona: "architect"},
	})
	if err != nil {
		t.Fatalf("PlanGroup: %v", err)
	}
	if len(models) != 2 || models[0] != "cheap-b" || models[1] != "cheap-a" {
		t.Fatalf("PlanGroup = %v, want [cheap-b cheap-a]", models)
	}
}
