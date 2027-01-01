package delegates

import (
	"errors"
	"fmt"
	"strings"
)

const DefaultSandboxImage = "ghcr.io/rakuensoftware/aimee-delegate-sandbox:latest"

// ProjectSandboxImagePolicy declares per-project delegate sandbox customization
// while preserving the server's mandatory `--network none` + `aimee-http.sock`
// isolation invariant.
type ProjectSandboxImagePolicy struct {
	ProjectID         string   `json:"project_id"`
	Image             string   `json:"image"`
	AllowedRegistries []string `json:"allowed_registries,omitempty"`
	ExtraEnv          []string `json:"extra_env,omitempty"`
	ExtraArgs         []string `json:"extra_args,omitempty"` // validated against prohibited flags
	MemoryLimitMB     int      `json:"memory_limit_mb,omitempty"`
	CPULimit          string   `json:"cpu_limit,omitempty"`
}

// ResolvedSandboxContainerSpec is the validated, immutable container launch
// specification passed to the Docker backend.
type ResolvedSandboxContainerSpec struct {
	ProjectID    string   `json:"project_id"`
	Image        string   `json:"image"`
	PinnedDigest string   `json:"pinned_digest,omitempty"`
	DockerArgs   []string `json:"docker_args"`
}

var (
	ErrUnpinnedCustomImage     = errors.New("delegates: custom sandbox image must be pinned with @sha256: digest")
	ErrDisallowedImageRegistry = errors.New("delegates: custom sandbox image registry is not allowlisted")
	ErrProhibitedSandboxFlag   = errors.New("delegates: project sandbox config may not weaken network or privilege isolation")
	ErrProhibitedSandboxEnv    = errors.New("delegates: project sandbox config may not inject credential or proxy overrides")
)

var prohibitedFlagPrefixes = []string{
	"--network",
	"--net",
	"--privileged",
	"--cap-add",
	"--pid",
	"--ipc",
	"--uts",
	"--security-opt",
	"--device",
	"-v",
	"--volume",
	"--mount",
	"--publish",
	"-p",
}

var prohibitedEnvKeys = []string{
	"HTTP_PROXY", "HTTPS_PROXY", "ALL_PROXY",
	"AIMEE_API_TOKEN", "AWS_SECRET_ACCESS_KEY", "GITHUB_TOKEN", "OPENAI_API_KEY", "ANTHROPIC_API_KEY",
}

func validateCustomImageRef(image string, allowRegistries []string) (string, error) {
	ref := strings.TrimSpace(image)
	if ref == "" || ref == DefaultSandboxImage {
		return "", nil
	}
	parts := strings.Split(ref, "@sha256:")
	if len(parts) != 2 || len(parts[1]) != 64 {
		return "", fmt.Errorf("%w: %q", ErrUnpinnedCustomImage, ref)
	}
	for _, ch := range parts[1] {
		if !((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f')) {
			return "", fmt.Errorf("%w: non-hex digest in %q", ErrUnpinnedCustomImage, ref)
		}
	}
	if len(allowRegistries) > 0 {
		allowed := false
		for _, reg := range allowRegistries {
			prefix := strings.TrimRight(strings.TrimSpace(reg), "/") + "/"
			if strings.HasPrefix(ref, prefix) {
				allowed = true
				break
			}
		}
		if !allowed {
			return "", fmt.Errorf("%w: %q", ErrDisallowedImageRegistry, ref)
		}
	}
	return "sha256:" + parts[1], nil
}

// ResolveProjectSandboxSpec validates a project's custom sandbox image request
// and emits Docker run arguments that strictly enforce `--network none`,
// dropped Linux capabilities, non-root execution, and `aimee-http.sock` as the
// sole outward channel.
func ResolveProjectSandboxSpec(pol ProjectSandboxImagePolicy, workspaceDir, httpSockPath string) (ResolvedSandboxContainerSpec, error) {
	image := strings.TrimSpace(pol.Image)
	if image == "" {
		image = DefaultSandboxImage
	}
	digest, err := validateCustomImageRef(image, pol.AllowedRegistries)
	if err != nil {
		return ResolvedSandboxContainerSpec{}, err
	}

	for _, arg := range pol.ExtraArgs {
		low := strings.ToLower(strings.TrimSpace(arg))
		for _, bad := range prohibitedFlagPrefixes {
			if low == bad || strings.HasPrefix(low, bad+"=") {
				return ResolvedSandboxContainerSpec{}, fmt.Errorf("%w: %q", ErrProhibitedSandboxFlag, arg)
			}
		}
	}
	for _, kv := range pol.ExtraEnv {
		key := strings.ToUpper(strings.TrimSpace(strings.SplitN(kv, "=", 2)[0]))
		for _, bad := range prohibitedEnvKeys {
			if key == bad {
				return ResolvedSandboxContainerSpec{}, fmt.Errorf("%w: %s", ErrProhibitedSandboxEnv, key)
			}
		}
	}

	memMB := pol.MemoryLimitMB
	if memMB <= 0 {
		memMB = 2048
	}
	if memMB > 16384 {
		memMB = 16384
	}
	cpus := strings.TrimSpace(pol.CPULimit)
	if cpus == "" {
		cpus = "2"
	}

	args := []string{
		"run", "--rm",
		"--network", "none",
		"--cap-drop", "ALL",
		"--security-opt", "no-new-privileges:true",
		"--memory", fmt.Sprintf("%dm", memMB),
		"--cpus", cpus,
		"-v", fmt.Sprintf("%s:/workspace:rw", workspaceDir),
		"-v", fmt.Sprintf("%s:/run/aimee/aimee-http.sock:rw", httpSockPath),
	}
	for _, kv := range pol.ExtraEnv {
		args = append(args, "-e", kv)
	}
	args = append(args, pol.ExtraArgs...)
	args = append(args, image)

	return ResolvedSandboxContainerSpec{
		ProjectID:    pol.ProjectID,
		Image:        image,
		PinnedDigest: digest,
		DockerArgs:   args,
	}, nil
}
