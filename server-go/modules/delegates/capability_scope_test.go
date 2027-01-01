package delegates

import (
	"errors"
	"slices"
	"testing"
	"time"
)

func TestEffectiveCapabilitySetDisclosureDispatchParityAndImmutability(t *testing.T) {
	now := time.Date(2027, 1, 1, 12, 0, 0, 0, time.UTC)
	pmap := map[string]string{
		"read_file": "Read",
		"edit_file": "Edit",
		"grep":      "Grep",
		"git_push":  "GitPush",
	}
	in := CapabilityResolveInput{
		PrincipalID:     "user:alice",
		WorkspaceID:     "ws:repo-1",
		InvocationID:    "inv-42",
		ProviderID:      "claude",
		CatalogRevision: "cat-v7",
		AdapterRevision: "adp-v3",
		RoleName:        "reviewer",
		RoleTools:       []string{"read_file", "grep", "git_push"},
		OverrideTools:   []string{"read_file", "grep", "edit_file", "git_push"}, // edit_file NOT in role -> cannot widen
		DeniedTools:     []string{"git_push"},                                   // permission-denied clamp
		Grants: []CapabilityGrant{
			{Permission: "repo.read", Scope: "ws:repo-1", EnforcementPoint: "mount", Enforced: true},
		},
		ProviderMap: pmap,
		ExpiresAt:   now.Add(10 * time.Minute),
	}

	set, err := ResolveEffectiveCapabilitySet(in)
	if err != nil {
		t.Fatalf("resolve failed: %v", err)
	}

	// Mutating inputs after binding cannot widen the live invocation.
	in.RoleTools[0] = "bash"
	pmap["bash"] = "Bash"

	// Survivor order preserved & duplicates removed on disclosure.
	disclosed := set.DiscloseProviderTools([]string{"Grep", "Edit", "Read", "Grep", "GitPush", "Bash"})
	want := []string{"Grep", "Read"}
	if !slices.Equal(disclosed, want) {
		t.Fatalf("disclosed=%v want=%v", disclosed, want)
	}

	ctx := DispatchContext{
		PrincipalID:     "user:alice",
		WorkspaceID:     "ws:repo-1",
		InvocationID:    "inv-42",
		ProviderID:      "claude",
		CatalogRevision: "cat-v7",
		AdapterRevision: "adp-v3",
		ExpectedDigest:  set.SetDigest,
		Now:             now.Add(1 * time.Minute),
	}

	// Disclosed tools authorize; denied/unmapped/widened tools deny.
	canon, err := set.AuthorizeDispatch(ctx, "Read", nil)
	if err != nil || canon != "read_file" {
		t.Fatalf("expected read_file authorized, got canon=%q err=%v", canon, err)
	}
	for _, blocked := range []string{"Edit", "GitPush", "Bash"} {
		if _, err := set.AuthorizeDispatch(ctx, blocked, nil); !errors.Is(err, ErrCapabilityDenied) {
			t.Fatalf("expected %s denied, got %v", blocked, err)
		}
	}

	// execution-policy denial overrides capability membership.
	if _, err := set.AuthorizeDispatch(ctx, "Read", func(string) error { return errors.New("forbidden path") }); !errors.Is(err, ErrCapabilityDenied) {
		t.Fatalf("expected execution-policy denial, got %v", err)
	}

	// Cross-workspace / digest mismatch / expiry all fail closed.
	badCtx := ctx
	badCtx.WorkspaceID = "ws:other"
	if _, err := set.AuthorizeDispatch(badCtx, "Read", nil); !errors.Is(err, ErrCapabilityScopeMismatch) {
		t.Fatalf("expected scope mismatch, got %v", err)
	}
	expCtx := ctx
	expCtx.Now = now.Add(20 * time.Minute)
	if _, err := set.AuthorizeDispatch(expCtx, "Read", nil); !errors.Is(err, ErrCapabilityExpired) {
		t.Fatalf("expected expired, got %v", err)
	}
}

func TestEffectiveCapabilitySetBoundEmptyAndFailClosedErrors(t *testing.T) {
	// Unenforced permission grant fails closed.
	_, err := ResolveEffectiveCapabilitySet(CapabilityResolveInput{
		PrincipalID: "u", WorkspaceID: "w", InvocationID: "i",
		ProviderID: "p", CatalogRevision: "c", AdapterRevision: "a", RoleName: "r",
		Grants: []CapabilityGrant{{Permission: "net.egress", Scope: "*", EnforcementPoint: "api", Enforced: false}},
	})
	if !errors.Is(err, ErrCapabilityUnenforcedGrant) {
		t.Fatalf("expected ErrCapabilityUnenforcedGrant, got %v", err)
	}

	// Non-injective provider mapping fails closed.
	_, err = ResolveEffectiveCapabilitySet(CapabilityResolveInput{
		PrincipalID: "u", WorkspaceID: "w", InvocationID: "i",
		ProviderID: "p", CatalogRevision: "c", AdapterRevision: "a", RoleName: "r",
		RoleTools:   []string{"read_file", "grep"},
		ProviderMap: map[string]string{"read_file": "Same", "grep": "Same"},
	})
	if !errors.Is(err, ErrCapabilityAmbiguousMapping) {
		t.Fatalf("expected ErrCapabilityAmbiguousMapping, got %v", err)
	}

	// bound_empty discloses 0 and denies every dispatch with no fallback.
	empty, err := ResolveEffectiveCapabilitySet(CapabilityResolveInput{
		PrincipalID: "u", WorkspaceID: "w", InvocationID: "i",
		ProviderID: "p", CatalogRevision: "c", AdapterRevision: "a", RoleName: "readonly-none",
		RoleTools: nil,
	})
	if err != nil || empty.State != ScopeBoundEmpty {
		t.Fatalf("expected ScopeBoundEmpty, got %+v err=%v", empty, err)
	}
	if got := empty.DiscloseProviderTools([]string{"Read"}); len(got) != 0 {
		t.Fatalf("bound_empty disclosed %v", got)
	}
	if _, err := empty.AuthorizeDispatch(DispatchContext{
		PrincipalID: "u", WorkspaceID: "w", InvocationID: "i",
		ProviderID: "p", CatalogRevision: "c", AdapterRevision: "a", ExpectedDigest: empty.SetDigest,
	}, "Read", nil); !errors.Is(err, ErrCapabilityDenied) {
		t.Fatalf("bound_empty must deny dispatch, got %v", err)
	}
}
