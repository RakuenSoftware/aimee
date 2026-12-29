package engine

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"strings"

	"github.com/RakuenSoftware/aimee/server-go/modules/workflows/wfe"
)

func (r *NativeRunner) prOpen(ctx context.Context, req StepRequest) (StepResult, error) {
	if _, ok := req.Inputs["src"]; !ok {
		return StepResult{}, errors.New("pr.open missing src input")
	}
	item, err := r.db.WorkItem(ctx, req.WorkItem.ID)
	if err != nil {
		return StepResult{}, err
	}
	workdir, head, err := r.worktrees.Ensure(ctx, item, item.ParentID == "")
	if err != nil {
		return StepResult{}, err
	}
	baseKind := paramString(req.Node, "base", "default")
	base := ""
	switch baseKind {
	case "feature":
		if item.ParentID == "" {
			return StepResult{}, errors.New("base:feature requires a child workflow")
		}
		base = "aimee/feat/" + item.ParentID
	case "trunk", "default":
		// The root repository checkout is the proposal's admitted integration
		// lane. It need not match origin/HEAD (testing versus main, or a
		// deliberately pinned batch branch), and the forge resource plane
		// enforces this same checkout-derived base independently.
		base, err = repoIntegrationBranch(ctx, item.Repo)
		if err != nil {
			return StepResult{}, err
		}
	default:
		base = baseKind
	}
	baseConflict, detail, err := r.refreshPullRequestBase(ctx, workdir, base)
	if err != nil {
		return StepResult{}, err
	}
	if baseConflict {
		return StepResult{Status: StepPending, PauseReason: "base_integration_conflict", Detail: detail}, nil
	}
	spec, err := r.pullRequestSpec(ctx, req, item, workdir, head, base)
	if err != nil {
		return StepResult{}, err
	}
	if err := r.ensureRunnable(ctx, item.ID); err != nil {
		return StepResult{}, err
	}
	pr, err := r.forge.Open(ctx, item.Repo, workdir, head, base, spec)
	if err != nil {
		return StepResult{}, err
	}
	if err := r.db.SetPRRef(ctx, item.ID, pr.Ref); err != nil {
		return StepResult{}, err
	}
	encoded, _ := json.Marshal(pr)
	return StepResult{Status: StepAdvanced, ArtifactType: "pr", Artifact: string(encoded), ContentHash: wfe.Hash(encoded)}, nil
}

// refreshPullRequestBase makes the PR contract describe the remote target that
// the reviewer will actually merge into. A long-running workflow may have been
// admitted from a checkout whose origin/<base> was hours behind; generating the
// body from that stale ref both overstates the diff and hides integration
// conflicts. Fetch the exact target ref, integrate it into the managed head,
// and only then compute and publish the handoff.
func refreshPullRequestBase(ctx context.Context, workdir, base string) (bool, string, error) {
	return refreshPullRequestBaseWithIdentity(ctx, workdir, base, func() ([]string, error) {
		return gitIdentityArgs(), nil
	})
}

func (r *NativeRunner) refreshPullRequestBase(ctx context.Context, workdir, base string) (bool, string, error) {
	return refreshPullRequestBaseWithIdentity(ctx, workdir, base, func() ([]string, error) {
		return r.resolveGitIdentity(ctx, workdir)
	})
}

func refreshPullRequestBaseWithIdentity(ctx context.Context, workdir, base string,
	identity func() ([]string, error)) (bool, string, error) {
	if base == "" || strings.HasPrefix(base, "-") {
		return false, "", fmt.Errorf("invalid pull request base %q", base)
	}
	if _, err := gitText(ctx, workdir, "check-ref-format", "--branch", base); err != nil {
		return false, "", fmt.Errorf("invalid pull request base %q", base)
	}
	status, err := gitText(ctx, workdir, "status", "--porcelain")
	if err != nil {
		return false, "", err
	}
	if status != "" {
		return false, "", errors.New("refuse pull request handoff from a dirty worktree")
	}
	baseRef := "refs/remotes/origin/" + base
	refspec := "+refs/heads/" + base + ":" + baseRef
	if _, err := gitText(ctx, workdir, "fetch", "--no-tags", "origin", refspec); err != nil {
		return false, "", fmt.Errorf("refresh pull request base: %w", err)
	}
	// A fast-forward creates no commit and therefore needs no identity.
	if _, err := gitText(ctx, workdir, "merge", "--ff-only", baseRef); err == nil {
		return false, "", nil
	}
	ident, err := identity()
	if err != nil {
		return false, "", fmt.Errorf("resolve git identity: %w", err)
	}
	if len(ident) == 0 {
		return false, "", ErrGitIdentityMissing
	}
	if _, err := gitText(ctx, workdir, append(ident, "merge", "--no-edit", baseRef)...); err != nil {
		lower := strings.ToLower(err.Error())
		if strings.Contains(lower, "conflict") || strings.Contains(lower, "automatic merge failed") {
			_, _ = gitText(ctx, workdir, "merge", "--abort")
			return true, "remote base changed and conflicts with the assembled proposal; resolve the content conflict, then resume", nil
		}
		return false, "", fmt.Errorf("integrate pull request base: %w", err)
	}
	return false, "", nil
}

func (r *NativeRunner) gateCI(ctx context.Context, req StepRequest) (StepResult, error) {
	prRef, err := prInputRef(req)
	if err != nil {
		return StepResult{}, err
	}
	item, err := r.db.WorkItem(ctx, req.WorkItem.ID)
	if err != nil {
		return StepResult{}, err
	}
	workdir, _, err := r.worktrees.Ensure(ctx, item, item.ParentID == "")
	if err != nil {
		return StepResult{}, err
	}
	var (
		state  CIState
		detail string
	)
	if detailed, ok := r.forge.(interface {
		CIDetail(context.Context, string, string) (CIState, string, error)
	}); ok {
		state, detail, err = detailed.CIDetail(ctx, workdir, prRef)
	} else {
		state, err = r.forge.CI(ctx, workdir, prRef)
	}
	if err != nil {
		return StepResult{}, err
	}
	switch state {
	case CIPassed:
		return StepResult{Status: StepAdvanced, ArtifactType: "verdict", Artifact: "ci_passed"}, nil
	case CIFailed:
		msg := "CI failed"
		if detail != "" {
			msg = "CI failed: " + detail
		}
		return StepResult{Status: StepChanges, Detail: msg}, nil
	default:
		return StepResult{Status: StepPending, PauseReason: "ci_pending"}, nil
	}
}

func (r *NativeRunner) merge(ctx context.Context, req StepRequest) (StepResult, error) {
	prRef, err := prInputRef(req)
	if err != nil {
		return StepResult{}, err
	}
	item, err := r.db.WorkItem(ctx, req.WorkItem.ID)
	if err != nil {
		return StepResult{}, err
	}
	if item.ParentID == "" {
		return StepResult{}, errors.New("autonomous merge is allowed only for a slice into its parent feature branch")
	}
	workdir, _, err := r.worktrees.Ensure(ctx, item, false)
	if err != nil {
		return StepResult{}, err
	}
	base := "aimee/feat/" + item.ParentID
	if err := r.ensureRunnable(ctx, item.ID); err != nil {
		return StepResult{}, err
	}
	if err := r.forge.Merge(ctx, workdir, prRef, base); err != nil {
		if mergeErrIsConflict(err) {
			return StepResult{Status: StepFailed,
				Detail: "merge conflict needs a content decision, no retry can resolve it: " + err.Error()}, nil
		}
		return StepResult{Status: StepPending, PauseReason: "merge_pending", Detail: err.Error()}, nil
	}
	return StepResult{Status: StepAdvanced, ArtifactType: "none", Artifact: "merged"}, nil
}

func (r *NativeRunner) archive(ctx context.Context, req StepRequest) (StepResult, error) {
	item, err := r.db.WorkItem(ctx, req.WorkItem.ID)
	if err != nil {
		return StepResult{}, err
	}
	workdir, branch, err := r.worktrees.Ensure(ctx, item, true)
	if err != nil {
		return StepResult{}, err
	}
	source := item.SourcePath
	if source == "" {
		return StepResult{Status: StepAdvanced, ArtifactType: "branch", Artifact: branch}, nil
	}
	from := paramString(req.Node, "from", "docs/proposals/pending")
	to := paramString(req.Node, "to", "docs/proposals/done")
	cleanSource := filepath.Clean(source)
	if !strings.HasPrefix(cleanSource, filepath.Clean(from)+string(filepath.Separator)) {
		return StepResult{Status: StepAdvanced, ArtifactType: "branch", Artifact: branch}, nil
	}
	destination := filepath.Join(to, filepath.Base(cleanSource))
	if _, statErr := os.Stat(filepath.Join(workdir, cleanSource)); errors.Is(statErr, os.ErrNotExist) {
		return StepResult{Status: StepAdvanced, ArtifactType: "branch", Artifact: branch}, nil
	}
	if err := os.MkdirAll(filepath.Join(workdir, filepath.Dir(destination)), 0o755); err != nil {
		return StepResult{}, err
	}
	if _, err := gitText(ctx, workdir, "mv", "-f", cleanSource, destination); err != nil {
		return StepResult{}, err
	}
	if err := r.commitChanges(ctx, workdir, "archive proposal"); err != nil {
		return StepResult{}, err
	}
	head, err := gitText(ctx, workdir, "rev-parse", "HEAD")
	if err != nil {
		return StepResult{}, err
	}
	return StepResult{Status: StepAdvanced, ArtifactType: "branch", Artifact: branch, ContentHash: head}, nil
}

func prInputRef(req StepRequest) (string, error) {
	artifact, ok := req.Inputs["pr"]
	if !ok {
		return "", errors.New("PR-consuming block missing pr input")
	}
	var value struct {
		Ref string `json:"ref"`
	}
	if err := json.Unmarshal(artifact.Content, &value); err != nil || value.Ref == "" {
		return "", errors.New("PR input is invalid")
	}
	return value.Ref, nil
}
