package delegates

import (
	"errors"
	"slices"
	"strings"
	"testing"
)

func TestProjectSandboxImagePolicyAcceptsPinnedCustomImageAndEnforcesNetworkNone(t *testing.T) {
	digest := strings.Repeat("a", 64)
	spec, err := ResolveProjectSandboxSpec(ProjectSandboxImagePolicy{
		ProjectID:         "proj-rust",
		Image:             "ghcr.io/myorg/rust-toolchain@sha256:" + digest,
		AllowedRegistries: []string{"ghcr.io/myorg"},
		ExtraEnv:          []string{"CARGO_TERM_COLOR=never"},
		MemoryLimitMB:     4096,
	}, "/tmp/ws", "/run/aimee/aimee-http.sock")
	if err != nil {
		t.Fatalf("expected pinned custom image allowed, got %v", err)
	}
	if spec.PinnedDigest != "sha256:"+digest {
		t.Fatalf("unexpected digest: %q", spec.PinnedDigest)
	}
	if !slices.Contains(spec.DockerArgs, "none") || !slices.Contains(spec.DockerArgs, "--network") {
		t.Fatalf("--network none invariant missing: %v", spec.DockerArgs)
	}
	if !slices.Contains(spec.DockerArgs, "/run/aimee/aimee-http.sock:/run/aimee/aimee-http.sock:rw") {
		t.Fatalf("aimee-http.sock mount missing: %v", spec.DockerArgs)
	}
}

func TestProjectSandboxImagePolicyRejectsUnpinnedUntrustedAndIsolationEscapes(t *testing.T) {
	// Unpinned mutable tag refused.
	if _, err := ResolveProjectSandboxSpec(ProjectSandboxImagePolicy{
		ProjectID: "p1",
		Image:     "ghcr.io/myorg/rust:latest",
	}, "/tmp/ws", "/tmp/sock"); !errors.Is(err, ErrUnpinnedCustomImage) {
		t.Fatalf("expected ErrUnpinnedCustomImage, got %v", err)
	}

	// Untrusted registry refused.
	digest := strings.Repeat("b", 64)
	if _, err := ResolveProjectSandboxSpec(ProjectSandboxImagePolicy{
		ProjectID:         "p1",
		Image:             "evil.example.com/img@sha256:" + digest,
		AllowedRegistries: []string{"ghcr.io/myorg"},
	}, "/tmp/ws", "/tmp/sock"); !errors.Is(err, ErrDisallowedImageRegistry) {
		t.Fatalf("expected ErrDisallowedImageRegistry, got %v", err)
	}

	// Network or privilege escape flags refused.
	for _, flag := range []string{"--network=host", "--privileged", "--cap-add=NET_ADMIN", "-v=/etc:/hostetc"} {
		if _, err := ResolveProjectSandboxSpec(ProjectSandboxImagePolicy{
			ProjectID: "p1",
			ExtraArgs: []string{flag},
		}, "/tmp/ws", "/tmp/sock"); !errors.Is(err, ErrProhibitedSandboxFlag) {
			t.Fatalf("expected ErrProhibitedSandboxFlag for %s, got %v", flag, err)
		}
	}

	// Credential / proxy env injection refused.
	if _, err := ResolveProjectSandboxSpec(ProjectSandboxImagePolicy{
		ProjectID: "p1",
		ExtraEnv:  []string{"HTTPS_PROXY=http://attacker:8080"},
	}, "/tmp/ws", "/tmp/sock"); !errors.Is(err, ErrProhibitedSandboxEnv) {
		t.Fatalf("expected ErrProhibitedSandboxEnv, got %v", err)
	}
}
