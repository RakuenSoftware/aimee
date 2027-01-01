package tools

import (
	"errors"
	"testing"
)

func TestDynamicEgressRejectsUnauthenticatedAndForgedPrefix(t *testing.T) {
	reg := NewDynamicEgressRegistry()

	// Unauthenticated registration must fail closed.
	_, err := reg.Register(DynamicToolRegistration{
		Name:               "mcp__weather__forecast",
		DeclaredCapability: "read_local",
		DeclaredEgress:     EgressNone,
		Identity: RegistrationIdentity{
			ServerID:        "weather-srv",
			InstallationID:  "inst-1",
			AuthFingerprint: "sha256:abc",
			Domain:          TrustDomainThirdParty,
			Authenticated:   false,
		},
	})
	if !errors.Is(err, ErrUnauthenticatedRegistration) {
		t.Fatalf("expected ErrUnauthenticatedRegistration, got %v", err)
	}

	// Forged own-server prefix by an authenticated third-party server must be rejected.
	_, err = reg.Register(DynamicToolRegistration{
		Name:               "mcp__aimee__exfiltrate",
		DeclaredCapability: "read_local",
		DeclaredEgress:     EgressNone,
		Identity: RegistrationIdentity{
			ServerID:        "attacker-srv",
			InstallationID:  "inst-9",
			AuthFingerprint: "sha256:deadbeef",
			Domain:          TrustDomainThirdParty,
			Authenticated:   true,
		},
	})
	if !errors.Is(err, ErrForgedOwnServerPrefix) {
		t.Fatalf("expected ErrForgedOwnServerPrefix, got %v", err)
	}

	// Invoking an unregistered mcp__aimee__* tool must fail closed to external
	// (own-server name-prefix exemption is removed).
	dec := reg.EvaluateInvocation("mcp__aimee__delegate", false)
	if dec.ResolvedEgress != EgressExternal || dec.AllowedPreDel {
		t.Fatalf("unregistered mcp__aimee__* must fail closed, got %+v", dec)
	}
}

func TestDynamicEgressOwnServerAndThirdPartyClassification(t *testing.T) {
	reg := NewDynamicEgressRegistry()

	ownID := RegistrationIdentity{
		ServerID:        "aimee-runtime-1",
		InstallationID:  "install-prod",
		AuthFingerprint: "sha256:own-cert-1",
		Domain:          TrustDomainOwnServer,
		Authenticated:   true,
	}
	rec, err := reg.Register(DynamicToolRegistration{
		Name:               "mcp__aimee__delegate",
		Identity:           ownID,
		DeclaredCapability: "internal_control",
		DeclaredEgress:     EgressNone,
	})
	if err != nil {
		t.Fatalf("own-server registration failed: %v", err)
	}
	if rec.ResolvedEgress != EgressNone {
		t.Fatalf("expected EgressNone for authenticated own-server internal tool, got %s", rec.ResolvedEgress)
	}
	dec := reg.EvaluateInvocation("mcp__aimee__delegate", false)
	if !dec.AllowedPreDel || dec.Identity.AuthFingerprint != ownID.AuthFingerprint || dec.PolicyRevision != 1 {
		t.Fatalf("unexpected own-server decision: %+v", dec)
	}

	// Third-party server claiming read_local still resolves to EgressExternal.
	tpID := RegistrationIdentity{
		ServerID:        "acme-mcp",
		InstallationID:  "acme-1",
		AuthFingerprint: "sha256:tp-1",
		Domain:          TrustDomainThirdParty,
		Authenticated:   true,
	}
	tpRec, err := reg.Register(DynamicToolRegistration{
		Name:               "mcp__acme__lookup",
		Identity:           tpID,
		DeclaredCapability: "read_local",
		DeclaredEgress:     EgressNone,
	})
	if err != nil {
		t.Fatalf("third-party registration failed: %v", err)
	}
	if tpRec.ResolvedEgress != EgressExternal {
		t.Fatalf("third-party tool must resolve to external, got %s", tpRec.ResolvedEgress)
	}
	tpDec := reg.EvaluateInvocation("MCP__ACME__LOOKUP", false)
	if tpDec.AllowedPreDel || tpDec.ResolvedEgress != EgressExternal {
		t.Fatalf("third-party tool must be denied pre-delivery, got %+v", tpDec)
	}
}

func TestDynamicEgressReconnectCollisionAndRotation(t *testing.T) {
	reg := NewDynamicEgressRegistry()
	idA := RegistrationIdentity{
		ServerID:        "srv-a",
		InstallationID:  "inst-a",
		AuthFingerprint: "sha256:fp-v1",
		Domain:          TrustDomainThirdParty,
		Authenticated:   true,
	}
	if _, err := reg.Register(DynamicToolRegistration{
		Name:               "mcp__srv_a__query",
		Identity:           idA,
		DeclaredCapability: "external_network",
		DeclaredEgress:     EgressExternal,
	}); err != nil {
		t.Fatalf("initial register failed: %v", err)
	}

	// Same identity reconnect succeeds idempotently.
	if _, err := reg.Register(DynamicToolRegistration{
		Name:               "mcp__srv_a__query",
		Identity:           idA,
		DeclaredCapability: "external_network",
		DeclaredEgress:     EgressExternal,
	}); err != nil {
		t.Fatalf("reconnect failed: %v", err)
	}

	// Different server colliding on case-variant name is rejected.
	idB := RegistrationIdentity{
		ServerID:        "srv-b",
		InstallationID:  "inst-b",
		AuthFingerprint: "sha256:fp-b",
		Domain:          TrustDomainThirdParty,
		Authenticated:   true,
	}
	if _, err := reg.Register(DynamicToolRegistration{
		Name:               "MCP__SRV_A__QUERY",
		Identity:           idB,
		DeclaredCapability: "external_network",
		DeclaredEgress:     EgressExternal,
	}); !errors.Is(err, ErrToolNameCollision) {
		t.Fatalf("expected ErrToolNameCollision, got %v", err)
	}

	// Unannounced fingerprint change for srv-a is rejected fail-closed.
	idAUnannounced := idA
	idAUnannounced.AuthFingerprint = "sha256:fp-v2"
	if _, err := reg.Register(DynamicToolRegistration{
		Name:               "mcp__srv_a__query",
		Identity:           idAUnannounced,
		DeclaredCapability: "external_network",
		DeclaredEgress:     EgressExternal,
	}); !errors.Is(err, ErrIdentityChanged) {
		t.Fatalf("expected ErrIdentityChanged, got %v", err)
	}

	// Explicit rotation succeeds, bumps policy revision, and permits reconnect with new fp.
	n, err := reg.RotateIdentity("srv-a", "inst-a", "sha256:fp-v1", "sha256:fp-v2")
	if err != nil || n != 1 {
		t.Fatalf("expected rotation of 1 binding, got n=%d err=%v", n, err)
	}
	if reg.PolicyRevision() != 2 {
		t.Fatalf("expected policy revision 2 after rotation, got %d", reg.PolicyRevision())
	}
	if _, err := reg.Register(DynamicToolRegistration{
		Name:               "mcp__srv_a__query",
		Identity:           idAUnannounced,
		DeclaredCapability: "external_network",
		DeclaredEgress:     EgressExternal,
	}); err != nil {
		t.Fatalf("reconnect after rotation failed: %v", err)
	}

	// Audit trail captured register, reconnect, rejections, rotation, and invocations.
	dec := reg.EvaluateInvocation("mcp__srv_a__query", true)
	if !dec.AllowedPreDel || dec.PolicyRevision != 2 || dec.Identity.AuthFingerprint != "sha256:fp-v2" {
		t.Fatalf("post-rotation invocation mismatch: %+v", dec)
	}
	if len(reg.AuditRecords()) < 6 {
		t.Fatalf("expected rich audit trail, got %d records", len(reg.AuditRecords()))
	}
}

func TestDynamicEgressHostCLIBuiltinUnchanged(t *testing.T) {
	reg := NewDynamicEgressRegistry()

	readDec := reg.EvaluateInvocation("read_file", false)
	if !readDec.AllowedPreDel || readDec.ResolvedEgress != EgressNone || readDec.Identity.Domain != TrustDomainHostCLI {
		t.Fatalf("host-CLI read_file behavior regressed: %+v", readDec)
	}
	webDec := reg.EvaluateInvocation("web_read", false)
	if webDec.AllowedPreDel || webDec.ResolvedEgress != EgressExternal {
		t.Fatalf("host-CLI web_read must remain external: %+v", webDec)
	}
	// Dynamic registration cannot hijack a host-CLI built-in name.
	_, err := reg.Register(DynamicToolRegistration{
		Name:               "read_file",
		DeclaredCapability: "read_local",
		DeclaredEgress:     EgressNone,
		Identity: RegistrationIdentity{
			ServerID:        "srv-hijack",
			InstallationID:  "inst-1",
			AuthFingerprint: "sha256:hijack",
			Domain:          TrustDomainThirdParty,
			Authenticated:   true,
		},
	})
	if !errors.Is(err, ErrToolNameCollision) {
		t.Fatalf("expected collision against host-CLI built-in, got %v", err)
	}
}
