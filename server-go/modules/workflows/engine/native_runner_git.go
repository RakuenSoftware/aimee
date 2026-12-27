package engine

import (
	"bytes"
	"context"
	"errors"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"syscall"
	"time"

	"github.com/RakuenSoftware/aimee/server-go/modules/workflows/wfe"
	"github.com/RakuenSoftware/aimee/server-go/modules/workflows/workflowstore"
)

type Verifier interface {
	Verify(context.Context, string) error
}

type CommandVerifier struct {
	Command           []string
	RegressionCommand []string
	LockFile          string
}

const defaultCommandVerifyLock = "aimee-wfe-command-verify.lock"

// ErrGitIdentityMissing is a permanent deployment prerequisite, not a transient
// runner outage. The engine gives it a non-auto-resumed park reason so a missing
// install-time identity cannot launch a new implementation delegate every five
// seconds while no commit can succeed.
var ErrGitIdentityMissing = errors.New("git identity is not configured")

// gitIdentityArgs returns an explicit environment-provided identity for local
// development and tests. Production deliberately scrubs these values from the
// long-lived Go process and resolves the sealed install identity just in time
// through GitIdentityProvider instead.
//
// aimee has no ambient identity to fall back on: the server's git paths point
// GIT_CONFIG_GLOBAL and GIT_CONFIG_SYSTEM at /dev/null, so a commit carries the
// identity aimee supplies or it has no author and git refuses it.
//
// The WFE used to supply an aimee-wfe persona instead. That is worse than
// untidy: GitHub adds a Co-authored-by trailer to the squash of any PR whose
// commits carry two distinct authors, and the standing directive forbids those.
// One author, no trailer.
//
// Empty means the deployment configured none; callers refuse rather than commit
// anonymously.
func gitIdentityArgs() []string {
	name, email := os.Getenv("AIMEE_GIT_AUTHOR_NAME"), os.Getenv("AIMEE_GIT_AUTHOR_EMAIL")
	if strings.TrimSpace(name) == "" || strings.TrimSpace(email) == "" {
		return nil
	}
	return []string{"-c", "user.name=" + name, "-c", "user.email=" + email}
}

func defaultVerifyCommand() []string {
	// `git verify` is a key=value-style infrastructure command. Its machine
	// format is selected with format=json; `--json` is parsed as a value-taking
	// long flag and exits 2 before verification runs.
	return []string{"aimee", "git", "verify", "format=json"}
}

func (v CommandVerifier) Verify(ctx context.Context, workdir string) error {
	release, err := v.acquire(ctx)
	if err != nil {
		return err
	}
	defer release()

	command := v.Command
	if len(command) == 0 {
		command = defaultVerifyCommand()
	}
	cmd := exec.CommandContext(ctx, command[0], command[1:]...)
	cmd.Dir = workdir
	output, err := cmd.CombinedOutput()
	if err != nil {
		return fmt.Errorf("verify failed: %s", strings.TrimSpace(string(output)))
	}
	return nil
}

// acquire serializes repository-wide verification across workflow workers and
// server processes on the same host. The C unit suite still contains tests that
// bind process-global resources; independently isolated worktrees and HOME
// directories are not enough to make several complete suites safe in parallel.
// A file lock also releases automatically if the server crashes.
func (v CommandVerifier) acquire(ctx context.Context) (func(), error) {
	lockPath := strings.TrimSpace(v.LockFile)
	if lockPath == "" {
		lockPath = filepath.Join(os.TempDir(), defaultCommandVerifyLock)
	}
	lock, err := os.OpenFile(lockPath, os.O_CREATE|os.O_RDWR, 0o600)
	if err != nil {
		return nil, fmt.Errorf("open verifier lock: %w", err)
	}
	ticker := time.NewTicker(100 * time.Millisecond)
	defer ticker.Stop()
	for {
		err = syscall.Flock(int(lock.Fd()), syscall.LOCK_EX|syscall.LOCK_NB)
		if err == nil {
			return func() {
				_ = syscall.Flock(int(lock.Fd()), syscall.LOCK_UN)
				_ = lock.Close()
			}, nil
		}
		if !errors.Is(err, syscall.EWOULDBLOCK) && !errors.Is(err, syscall.EAGAIN) {
			_ = lock.Close()
			return nil, fmt.Errorf("lock verifier: %w", err)
		}
		select {
		case <-ctx.Done():
			_ = lock.Close()
			return nil, ctx.Err()
		case <-ticker.C:
		}
	}
}

func (r *NativeRunner) commitChanges(ctx context.Context, workdir, stage string) error {
	return commitChangesWithIdentity(ctx, workdir, stage, func() ([]string, error) {
		return r.resolveGitIdentity(ctx, workdir)
	})
}

func (r *NativeRunner) resolveGitIdentity(ctx context.Context, workdir string) ([]string, error) {
	if ident := gitIdentityArgs(); len(ident) > 0 {
		return ident, nil
	}
	provider, ok := r.forge.(GitIdentityProvider)
	if !ok {
		return nil, ErrGitIdentityMissing
	}
	identity, err := provider.Identity(ctx, workdir)
	if err != nil {
		return nil, err
	}
	return []string{"-c", "user.name=" + identity.Name, "-c", "user.email=" + identity.Email}, nil
}

func commitChanges(ctx context.Context, workdir, stage string) error {
	return commitChangesWithIdentity(ctx, workdir, stage, func() ([]string, error) {
		return gitIdentityArgs(), nil
	})
}

func commitChangesWithIdentity(ctx context.Context, workdir, stage string,
	identity func() ([]string, error)) error {
	if _, err := gitText(ctx, workdir, "add", "-A"); err != nil {
		return err
	}
	if err := validateStagedChanges(ctx, workdir); err != nil {
		return err
	}
	cmd := exec.CommandContext(ctx, "git", "-C", workdir, "diff", "--cached", "--quiet")
	if err := cmd.Run(); err == nil {
		return nil
	} else if exit, ok := err.(*exec.ExitError); !ok || exit.ExitCode() != 1 {
		return err
	}
	ident, err := identity()
	if err != nil {
		return fmt.Errorf("resolve git identity: %w", err)
	}
	if len(ident) == 0 {
		return fmt.Errorf("%w: seal AIMEE_GIT_AUTHOR_NAME and AIMEE_GIT_AUTHOR_EMAIL at install",
			ErrGitIdentityMissing)
	}
	_, err = gitText(ctx, workdir, append(ident, "commit", "-m", "wfe: "+stage)...)
	return err
}

const maxDirectGitBlobBytes int64 = 100 * 1024 * 1024

func isCoreDumpName(name string) bool {
	base := filepath.Base(name)
	if base == "core" {
		return true
	}
	if !strings.HasPrefix(base, "core.") || len(base) == len("core.") {
		return false
	}
	for _, r := range base[len("core."):] {
		if r < '0' || r > '9' {
			return false
		}
	}
	return true
}

// validateStagedChanges keeps process crash artifacts and forge-rejected giant
// blobs out of autonomous commits. Core dumps are disposable products of a
// failed verifier, never proposal output, so remove them. Other giant files are
// preserved in the worktree but fail closed with an actionable diagnostic.
func validateStagedChanges(ctx context.Context, workdir string) error {
	cmd := exec.CommandContext(ctx, "git", "-C", workdir, "diff", "--cached", "--name-only", "-z", "--diff-filter=ACMR")
	out, err := cmd.CombinedOutput()
	if err != nil {
		return fmt.Errorf("list staged paths: %s", strings.TrimSpace(string(out)))
	}
	for _, raw := range strings.Split(string(out), "\x00") {
		if raw == "" {
			continue
		}
		path := filepath.Join(workdir, filepath.FromSlash(raw))
		info, statErr := os.Lstat(path)
		if statErr != nil || !info.Mode().IsRegular() {
			continue
		}
		if isCoreDumpName(raw) {
			if removeErr := os.Remove(path); removeErr != nil {
				return fmt.Errorf("remove verifier core dump %s: %w", raw, removeErr)
			}
			if _, addErr := gitText(ctx, workdir, "add", "-A", "--", raw); addErr != nil {
				return addErr
			}
			continue
		}
		if info.Size() > maxDirectGitBlobBytes {
			_, _ = gitText(ctx, workdir, "reset", "-q", "HEAD", "--", raw)
			return fmt.Errorf("refusing to commit %s: %d bytes exceeds GitHub's 100 MiB blob limit", raw, info.Size())
		}
	}
	return nil
}

// integrateFeatureBase merges the parent feature branch (aimee/feat/<parentID>)
// into a slice worktree so a dependent slice picks up siblings that merged after
// its worktree was cut. aimee/feat/<parent> is a LOCAL ref that sibling merge
// steps advance in the shared ref store, so this is a pure-local merge — no fetch,
// which also keeps this off the fleet-wide credential rate limiter. It merges
// (never rebases) to preserve SHAs the downstream merge-into-feature and PR diff
// depend on.
//
// Returns ("", nil) when there is nothing to integrate (base absent, or already an
// ancestor of HEAD) or the merge succeeds. On a conflicting/failed merge it never
// leaves a half-merged tree: it aborts, hard-resets as a last resort to guarantee a
// clean worktree, and returns the park reason "base_integration_conflict" so the
// slice surfaces distinctly instead of masquerading as convergence_no_progress or
// poisoning the reused worktree.
// branchHasWorkOverBase reports whether this slice's branch carries any commit
// beyond the feature base it was cut from -- i.e. whether the slice has already
// produced work, regardless of what the current attempt did.
//
// Answers false when the base cannot be resolved. That preserves the existing
// stricter behaviour rather than letting an unresolved base excuse a genuinely
// empty slice: an unverifiable claim of work is not work.
func branchHasWorkOverBase(ctx context.Context, workdir, parentID string) bool {
	if parentID == "" {
		return false
	}
	// One definition of "the feature tip" for every consumer -- see featureBaseRef.
	base := featureBaseRef(ctx, workdir, parentID)
	if base == "" {
		return false
	}
	count, err := gitText(ctx, workdir, "rev-list", "--count", base+"..HEAD")
	if err != nil {
		return false
	}
	return strings.TrimSpace(count) != "" && strings.TrimSpace(count) != "0"
}

// featureBaseRef resolves the ref carrying the feature branch's real tip, or ""
// when it cannot be resolved.
//
// A slice merges through the FORGE, which advances the remote feature branch.
// Nothing advances the local aimee/feat/<parent> ref, so reading it locally hands
// slice N+1 the state the run started with and every slice that already landed is
// invisible. Measured on wi_f96d4b18: local e161dd34, remote da80f8e7, with the
// merged file absent locally.
//
// #2023 fixed this for the base a slice worktree is CUT from. This is the second
// consumer -- the merge that brings the feature branch INTO an existing slice --
// and it had the same stale read, so the intended
// "branch from the feature tip, merge back on completion" cycle only ever saw the
// original tip. Fetch, then prefer the remote ref, falling back to the local one
// when there is no remote (offline or a fresh repo).
func featureBaseRef(ctx context.Context, workdir, parentID string) string {
	if parentID == "" {
		return ""
	}
	local := "aimee/feat/" + parentID
	remote := "origin/" + local
	_, _ = gitText(ctx, workdir, "fetch", "--quiet", "origin",
		"+refs/heads/"+local+":refs/remotes/"+remote)
	if _, err := gitText(ctx, workdir, "rev-parse", "--verify", "--quiet", remote+"^{commit}"); err == nil {
		return remote
	}
	if _, err := gitText(ctx, workdir, "rev-parse", "--verify", "--quiet", local+"^{commit}"); err == nil {
		return local
	}
	return ""
}

func integrateFeatureBase(ctx context.Context, workdir, parentID string) (string, error) {
	return integrateFeatureBaseWithIdentity(ctx, workdir, parentID, func() ([]string, error) {
		return gitIdentityArgs(), nil
	})
}

func (r *NativeRunner) integrateFeatureBase(ctx context.Context, workdir, parentID string) (string, error) {
	return integrateFeatureBaseWithIdentity(ctx, workdir, parentID, func() ([]string, error) {
		return r.resolveGitIdentity(ctx, workdir)
	})
}

func integrateFeatureBaseWithIdentity(ctx context.Context, workdir, parentID string,
	identity func() ([]string, error)) (string, error) {
	base := featureBaseRef(ctx, workdir, parentID)
	// The feature branch may not exist yet (first generation, before any slice has
	// merged into it) — nothing to integrate.
	if base == "" {
		return "", nil
	}
	// Already contains the base tip: merge would be a no-op.
	if _, err := gitText(ctx, workdir, "merge-base", "--is-ancestor", base, "HEAD"); err == nil {
		return "", nil
	}
	// A fast-forward creates no commit and therefore needs no identity.
	if _, err := gitText(ctx, workdir, "merge", "--ff-only", base); err == nil {
		return "", nil
	}
	ident, err := identity()
	if err != nil {
		return "", fmt.Errorf("resolve git identity: %w", err)
	}
	if len(ident) == 0 {
		return "", ErrGitIdentityMissing
	}
	if _, err := gitText(ctx, workdir, append(ident, "merge", "--no-edit", base)...); err == nil {
		return "", nil
	}
	// Merge failed (conflict or otherwise): restore a clean worktree before parking.
	_, _ = gitText(ctx, workdir, "merge", "--abort")
	if status, _ := gitText(ctx, workdir, "status", "--porcelain"); status != "" {
		_, _ = gitText(ctx, workdir, "reset", "--hard", "HEAD")
	}
	return "base_integration_conflict", nil
}

func (r *NativeRunner) freeze(ctx context.Context, req StepRequest) (StepResult, error) {
	item, err := r.db.WorkItem(ctx, req.WorkItem.ID)
	if err != nil {
		return StepResult{}, err
	}
	workdir, _, err := r.worktrees.Ensure(ctx, item, item.ParentID == "")
	if err != nil {
		return StepResult{}, err
	}
	diff, err := frozenWorktreeDiff(ctx, item, workdir)
	if err != nil {
		return StepResult{}, err
	}
	if strings.TrimSpace(diff) == "" {
		// The slice produced no net change vs its base — its work is already present
		// (e.g. a sibling merged it and base-integration pulled it in) or the task was
		// a no-op. Freezing an empty diff sends an empty artifact through review, which
		// rejects it, looping the slice to convergence_no_progress. There is nothing to
		// review, PR, or merge, so complete the slice as an accepted no-op.
		return StepResult{Status: StepAccepted, Detail: "no-op: empty diff vs base"}, nil
	}
	if item.ParentID != "" {
		base, err := frozenWorktreeBase(ctx, item, workdir)
		if err != nil {
			return StepResult{}, err
		}
		creates, err := frozenWorktreeCreates(ctx, workdir, base)
		if err != nil {
			return StepResult{}, err
		}
		conflict, err := r.db.ClaimFrozenCreates(ctx, item.ParentID, item.ID, creates)
		if err != nil {
			return StepResult{}, err
		}
		if conflict != nil {
			return StepResult{Status: StepFailed, Detail: fmt.Sprintf(
				"sibling frozen-diff collision: path %q was divergently created by slices %s and %s",
				conflict.Path, conflict.ExistingWorkItem, conflict.ConflictingWorkItem)}, nil
		}
	}
	return StepResult{Status: StepAdvanced, ArtifactType: "frozen_diff", Artifact: diff, ContentHash: wfe.Hash([]byte(diff))}, nil
}

func frozenWorktreeBase(ctx context.Context, item workflowstore.WorkItem, workdir string) (string, error) {
	base := ""
	if item.ParentID != "" {
		// Slice PRs merge through the forge, which advances the remote feature
		// branch while the local aimee/feat/<parent> ref stays at the run's
		// starting point.  Freeze against the same fetched feature tip used by
		// slice creation/integration; otherwise every later slice's review
		// artifact incorrectly includes all previously merged sibling work.
		base = featureBaseRef(ctx, workdir, item.ParentID)
		if base == "" {
			return "", errors.New("parent feature branch is unavailable")
		}
	} else {
		trunk, e := repoDefaultBranch(ctx, workdir)
		if e != nil {
			return "", e
		}
		base = "origin/" + trunk
	}
	return base, nil
}

func frozenWorktreeDiff(ctx context.Context, item workflowstore.WorkItem, workdir string) (string, error) {
	base, err := frozenWorktreeBase(ctx, item, workdir)
	if err != nil {
		return "", err
	}
	diff, err := gitText(ctx, workdir, "--no-pager", "diff", "--full-index", base+"...HEAD")
	if err != nil {
		return "", err
	}
	return diff, nil
}

func frozenWorktreeCreates(ctx context.Context, workdir, base string) ([]workflowstore.FrozenCreate, error) {
	cmd := exec.CommandContext(ctx, "git", "-C", workdir, "diff", "--name-only", "--diff-filter=A",
		"--no-renames", "-z", base+"...HEAD")
	output, err := cmd.CombinedOutput()
	if err != nil {
		return nil, fmt.Errorf("list frozen created paths: %w: %s", err, strings.TrimSpace(string(output)))
	}
	parts := bytes.Split(output, []byte{0})
	creates := make([]workflowstore.FrozenCreate, 0, len(parts))
	for _, raw := range parts {
		if len(raw) == 0 {
			continue
		}
		path := string(raw)
		hash, err := gitText(ctx, workdir, "rev-parse", "HEAD:"+path)
		if err != nil {
			return nil, fmt.Errorf("resolve frozen created path %q: %w", path, err)
		}
		creates = append(creates, workflowstore.FrozenCreate{Path: path, ContentHash: hash})
	}
	return creates, nil
}
