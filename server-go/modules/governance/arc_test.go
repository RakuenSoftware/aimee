package governance

import (
	"crypto/ed25519"
	"crypto/rand"
	"errors"
	"testing"
	"time"
)

func TestGovernanceThreePartArcAttestationPostureAndIdentityTrust(t *testing.T) {
	now := time.Date(2027, 1, 1, 12, 0, 0, 0, time.UTC)
	pub, priv, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}

	// Part 1: Attestable WORM enforcement ledger + signed bundle + tamper detection.
	log := NewWORMAttestationLog()
	log.Append("alice", "tool.exec", "bash", "capability_scope", "allow", "rev-1", "bound", now)
	log.Append("alice", "git.push", "origin/main", "egress_boundary", "deny", "rev-1", "pre-delivery", now.Add(time.Second))
	bundle, err := log.ExportSignedBundle(priv, now.Add(2*time.Second))
	if err != nil {
		t.Fatalf("export bundle failed: %v", err)
	}
	if err := VerifyAttestationBundle(bundle, pub); err != nil {
		t.Fatalf("verify valid bundle failed: %v", err)
	}
	tampered := bundle
	tampered.Records = append([]VerdictRecord(nil), bundle.Records...)
	tampered.Records[1].Verdict = "allow"
	if err := VerifyAttestationBundle(tampered, pub); err == nil {
		t.Fatal("tampered verdict bundle must fail verification")
	}

	// Part 2: Unified posture surface rejects autonomous execution with disabled mandatory gates.
	strict, err := ResolvePostureSurface(PostureStrict, "rev-1")
	if err != nil || ValidatePolicySurface(strict) != nil {
		t.Fatalf("strict posture should validate: %+v err=%v", strict, err)
	}
	unsafe := strict
	unsafe.Gates = map[string]GateMode{"egress_boundary": GateShadow}
	if err := ValidatePolicySurface(unsafe); !errors.Is(err, ErrUnsafeAutonomousPosture) {
		t.Fatalf("expected ErrUnsafeAutonomousPosture, got %v", err)
	}

	// Part 3: Fleet registry, bounded scope-narrowing delegation chains, and signed artifacts.
	fleet := NewFleetRegistry(3)
	fleet.RegisterAgent(AgentIdentity{AgentID: "coord", Role: "coordinator", CertFP: "fp-1", Registered: now})
	fleet.RegisterAgent(AgentIdentity{AgentID: "worker", Role: "engineer", CertFP: "fp-2", Registered: now})
	fleet.RegisterAgent(AgentIdentity{AgentID: "helper", Role: "reviewer", CertFP: "fp-3", Registered: now})
	fleet.AddTrustedSigner("release-ci", pub)

	eff, err := fleet.VerifyDelegationChain([]DelegationLink{
		{FromAgentID: "coord", ToAgentID: "worker", Scopes: []string{"repo.read", "repo.write"}, ExpiresAt: now.Add(time.Hour)},
		{FromAgentID: "worker", ToAgentID: "helper", Scopes: []string{"repo.read"}, ExpiresAt: now.Add(time.Hour)},
	}, now)
	if err != nil || len(eff) != 1 || eff[0] != "repo.read" {
		t.Fatalf("valid narrowed delegation failed: eff=%v err=%v", eff, err)
	}
	// Scope escalation rejected.
	if _, err := fleet.VerifyDelegationChain([]DelegationLink{
		{FromAgentID: "coord", ToAgentID: "worker", Scopes: []string{"repo.read"}, ExpiresAt: now.Add(time.Hour)},
		{FromAgentID: "worker", ToAgentID: "helper", Scopes: []string{"repo.read", "deploy.prod"}, ExpiresAt: now.Add(time.Hour)},
	}, now); !errors.Is(err, ErrDelegationScopeEscalated) {
		t.Fatalf("expected ErrDelegationScopeEscalated, got %v", err)
	}
	// Cycle rejected.
	if _, err := fleet.VerifyDelegationChain([]DelegationLink{
		{FromAgentID: "coord", ToAgentID: "worker", Scopes: []string{"repo.read"}, ExpiresAt: now.Add(time.Hour)},
		{FromAgentID: "worker", ToAgentID: "coord", Scopes: []string{"repo.read"}, ExpiresAt: now.Add(time.Hour)},
	}, now); !errors.Is(err, ErrDelegationCycleDetected) {
		t.Fatalf("expected ErrDelegationCycleDetected, got %v", err)
	}
	// Revoked agent rejected.
	fleet.RevokeAgent("helper", now)
	if _, err := fleet.VerifyDelegationChain([]DelegationLink{
		{FromAgentID: "coord", ToAgentID: "helper", Scopes: []string{"repo.read"}, ExpiresAt: now.Add(time.Hour)},
	}, now); !errors.Is(err, ErrAgentUnknownOrRevoked) {
		t.Fatalf("expected ErrAgentUnknownOrRevoked, got %v", err)
	}

	// Signed executable artifact verification.
	bin := []byte("ELF-mock-module-binary")
	art := SignExecutableArtifact("mod-foo", "1.0.0", "release-ci", bin, priv)
	if err := fleet.VerifyExecutableArtifact(art, bin); err != nil {
		t.Fatalf("valid artifact failed verification: %v", err)
	}
	if err := fleet.VerifyExecutableArtifact(art, []byte("tampered-binary")); !errors.Is(err, ErrArtifactTrustFailed) {
		t.Fatalf("tampered artifact must fail verification, got %v", err)
	}
}
