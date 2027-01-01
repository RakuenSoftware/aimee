package governance

import (
	"errors"
	"fmt"
	"strings"
)

// PostureProfile defines a coherent single-surface governance posture so
// autonomous execution never runs with defensive gates silently disabled.
type PostureProfile string

const (
	PostureStrict    PostureProfile = "strict"
	PostureBalanced  PostureProfile = "balanced"
	PostureAuditOnly PostureProfile = "audit_only"
)

// GateMode describes how an individual defensive gate operates under a posture.
type GateMode string

const (
	GateEnforce GateMode = "enforce"
	GateShadow  GateMode = "shadow"
	GateOff     GateMode = "off"
)

// GovernancePolicySurface is the single consolidated policy declaration binding
// autonomous execution mode to defensive gate states and oversight defaults.
type GovernancePolicySurface struct {
	PolicyRev                 string              `json:"policy_rev"`
	Profile                   PostureProfile      `json:"profile"`
	AutonomousExecution       bool                `json:"autonomous_execution"`
	RequireHumanApprovalForPR bool                `json:"require_human_approval_for_pr"`
	Gates                     map[string]GateMode `json:"gates"`
}

var (
	ErrUnknownPostureProfile   = errors.New("governance: unknown posture profile")
	ErrUnsafeAutonomousPosture = errors.New("governance: autonomous execution requires mandatory defensive gates in enforce mode")
)

var mandatoryAutonomousGates = []string{
	"egress_boundary",
	"provenance_tier",
	"capability_scope",
	"worm_audit",
	"secret_redaction",
}

// ResolvePostureSurface builds the canonical policy surface for a named posture.
func ResolvePostureSurface(profile PostureProfile, policyRev string) (GovernancePolicySurface, error) {
	switch profile {
	case PostureStrict:
		return GovernancePolicySurface{
			PolicyRev:                 policyRev,
			Profile:                   PostureStrict,
			AutonomousExecution:       true,
			RequireHumanApprovalForPR: true,
			Gates: map[string]GateMode{
				"egress_boundary":  GateEnforce,
				"provenance_tier":  GateEnforce,
				"capability_scope": GateEnforce,
				"worm_audit":       GateEnforce,
				"secret_redaction": GateEnforce,
				"artifact_signing": GateEnforce,
			},
		}, nil
	case PostureBalanced:
		return GovernancePolicySurface{
			PolicyRev:                 policyRev,
			Profile:                   PostureBalanced,
			AutonomousExecution:       true,
			RequireHumanApprovalForPR: false,
			Gates: map[string]GateMode{
				"egress_boundary":  GateEnforce,
				"provenance_tier":  GateEnforce,
				"capability_scope": GateEnforce,
				"worm_audit":       GateEnforce,
				"secret_redaction": GateEnforce,
				"artifact_signing": GateShadow,
			},
		}, nil
	case PostureAuditOnly:
		return GovernancePolicySurface{
			PolicyRev:                 policyRev,
			Profile:                   PostureAuditOnly,
			AutonomousExecution:       false,
			RequireHumanApprovalForPR: true,
			Gates: map[string]GateMode{
				"egress_boundary":  GateShadow,
				"provenance_tier":  GateShadow,
				"capability_scope": GateShadow,
				"worm_audit":       GateEnforce,
				"secret_redaction": GateEnforce,
				"artifact_signing": GateShadow,
			},
		}, nil
	default:
		return GovernancePolicySurface{}, fmt.Errorf("%w: %q", ErrUnknownPostureProfile, profile)
	}
}

// ValidatePolicySurface fails closed whenever autonomous execution is enabled
// while any mandatory defensive gate is off or shadow-only.
func ValidatePolicySurface(s GovernancePolicySurface) error {
	if strings.TrimSpace(s.PolicyRev) == "" {
		return errors.New("governance: policy_rev is required")
	}
	if !s.AutonomousExecution {
		return nil
	}
	for _, g := range mandatoryAutonomousGates {
		if s.Gates[g] != GateEnforce {
			return fmt.Errorf("%w: gate %q is %q", ErrUnsafeAutonomousPosture, g, s.Gates[g])
		}
	}
	return nil
}
