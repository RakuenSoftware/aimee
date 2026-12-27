package engine

import (
	"bytes"
	"context"
	"errors"
	"fmt"
	"os/exec"
	"path/filepath"
	"strings"

	"github.com/RakuenSoftware/aimee/server-go/modules/workflows/workflowstore"
)

const (
	maxPullRequestTitleRunes = 96
	maxRequestBodyBytes      = 12_000
	maxPlanBodyBytes         = 8_000
	maxPullRequestBodyBytes  = 55_000
	maxDiffHighlightBytes    = 64_000
	maxDiffHighlights        = 8
	maxChangedFilesBodyBytes = 8_000
	maxDiffstatBodyBytes     = 4_000
)

func reviewProposalPath(item workflowstore.WorkItem) string {
	path := filepath.ToSlash(strings.TrimSpace(item.SourcePath))
	if path == "" || filepath.IsAbs(path) || strings.HasPrefix(path, "../") {
		return ""
	}
	return strings.Replace(path, "/proposals/pending/", "/proposals/done/", 1)
}

type boundedOutput struct {
	bytes.Buffer
	limit int
}

func (output *boundedOutput) Write(value []byte) (int, error) {
	written := len(value)
	remaining := output.limit - output.Len()
	if remaining <= 0 {
		return written, nil
	}
	if len(value) > remaining {
		value = value[:remaining]
	}
	_, _ = output.Buffer.Write(value)
	return written, nil
}

// boundedGitDiff captures enough of a diff to show representative concrete
// edits without allowing a generated or binary-heavy patch to consume
// unbounded server memory while the handoff is being assembled.
func boundedGitDiff(ctx context.Context, workdir, revision string) (string, error) {
	command := exec.CommandContext(ctx, "git", "-C", workdir, "--no-pager", "diff", "--no-color",
		"--unified=0", "--find-renames", revision)
	output := boundedOutput{limit: maxDiffHighlightBytes}
	stderr := boundedOutput{limit: 4_000}
	command.Stdout = &output
	command.Stderr = &stderr
	if err := command.Run(); err != nil {
		return "", fmt.Errorf("git diff highlights: %s", strings.TrimSpace(stderr.String()))
	}
	return output.String(), nil
}

func parsePullRequestFiles(nameStatus string) []string {
	fields := strings.Split(nameStatus, "\x00")
	files := make([]string, 0, len(fields)/2)
	for index := 0; index < len(fields); {
		status := strings.TrimSpace(fields[index])
		index++
		if status == "" || index >= len(fields) {
			continue
		}
		from := fields[index]
		index++
		switch status[0] {
		case 'R', 'C':
			if index >= len(fields) {
				return files
			}
			to := fields[index]
			index++
			if status[0] == 'R' && strings.Contains(filepath.ToSlash(from), "/proposals/pending/") &&
				strings.Contains(filepath.ToSlash(to), "/proposals/done/") {
				unchanged := ""
				if status == "R100" {
					unchanged = " without changing its contents"
				}
				files = append(files, fmt.Sprintf("- Archived `%s` as `%s`%s.", from, to, unchanged))
			} else {
				verb := "Renamed"
				if status[0] == 'C' {
					verb = "Copied"
				}
				files = append(files, fmt.Sprintf("- %s `%s` to `%s`.", verb, from, to))
			}
		default:
			verb := map[byte]string{'A': "Added", 'D': "Removed", 'M': "Updated", 'T': "Changed"}[status[0]]
			if verb == "" {
				verb = "Changed"
			}
			files = append(files, fmt.Sprintf("- %s `%s`.", verb, from))
		}
	}
	return files
}

func (r *NativeRunner) pullRequestSpec(ctx context.Context, req StepRequest, item workflowstore.WorkItem,
	workdir, head, base string) (PullRequestSpec, error) {
	title := strings.TrimSpace(paramString(req.Node, "title", ""))
	if title == "" {
		var err error
		title, err = pullRequestTitle(req.Proposal)
		if err != nil {
			return PullRequestSpec{}, err
		}
	} else {
		title = normalizePullRequestTitle(title)
		if title == "" {
			return PullRequestSpec{}, errors.New("configured pull request title is not meaningful")
		}
	}

	baseRef := "refs/remotes/origin/" + base
	if _, err := gitText(ctx, workdir, "rev-parse", "--verify", baseRef); err != nil {
		baseRef = base
	}
	revision := baseRef + "...HEAD"
	stat, err := gitText(ctx, workdir, "diff", "--stat", "--find-renames", revision)
	if err != nil {
		return PullRequestSpec{}, fmt.Errorf("build pull request change summary: %w", err)
	}
	if stat == "" {
		return PullRequestSpec{}, errors.New("refuse pull request handoff with an empty diff")
	}
	nameStatus, err := gitText(ctx, workdir, "diff", "--name-status", "--find-renames", "-z", revision)
	if err != nil {
		return PullRequestSpec{}, fmt.Errorf("build pull request file summary: %w", err)
	}
	files := parsePullRequestFiles(nameStatus)
	if len(files) == 0 {
		return PullRequestSpec{}, errors.New("refuse pull request handoff without changed-file details")
	}
	diff, err := boundedGitDiff(ctx, workdir, revision)
	if err != nil {
		return PullRequestSpec{}, err
	}
	highlights := parseDiffHighlights(diff)

	draft := item.ParentID == ""
	var approvedPlan []byte
	if draft {
		approvedPlan, err = r.artifacts.Plan(item.ID)
		if err != nil {
			return PullRequestSpec{}, fmt.Errorf("load approved plan for pull request: %w", err)
		}
		if strings.TrimSpace(string(approvedPlan)) == "" {
			return PullRequestSpec{}, errors.New("refuse final pull request handoff without an approved plan")
		}
	}
	details := pullRequestProposalDetails(req.Proposal, title)
	var body strings.Builder
	if draft {
		body.WriteString("## What this proposal does\n\n")
	} else {
		body.WriteString("## Slice outcome\n\n")
	}
	body.WriteString(boundedMarkdown(redactPullRequestMarkdown(details.Goal), 3_000))
	body.WriteString("\n\n## What changed\n\n")
	if strings.TrimSpace(details.Scope) != "" {
		body.WriteString(boundedMarkdown(redactPullRequestMarkdown(details.Scope), 8_000))
		body.WriteString("\n\n")
	}
	body.WriteString("### Files in this PR\n\n")
	body.WriteString(boundedText(strings.Join(files, "\n"), maxChangedFilesBodyBytes,
		"…\n\n_Changed-file list truncated; use the PR Files tab for the complete list._"))
	body.WriteString("\n")
	if len(highlights) > 0 {
		body.WriteString("\n### Representative concrete edits\n\n")
		body.WriteString(strings.Join(highlights, "\n"))
		body.WriteString("\n")
	}
	body.WriteString("\n<details>\n<summary>Diffstat</summary>\n\n```text\n")
	body.WriteString(boundedText(stat, maxDiffstatBodyBytes, "…\n(diffstat truncated; see the PR Files tab)"))
	body.WriteString("\n```\n\n</details>\n")

	if draft {
		children, err := r.db.Children(ctx, item.ID)
		if err != nil {
			return PullRequestSpec{}, fmt.Errorf("load implementation slices for pull request: %w", err)
		}
		body.WriteString("\n## Verification\n\n")
		fmt.Fprintf(&body, "- Approved implementation plan completed.\n- %d implementation slice(s) completed their review, CI, and feature-branch integration gates.\n", len(children))
		for _, child := range children {
			if strings.TrimSpace(child.PRRef) != "" {
				label := child.ID
				if proposal, proposalErr := r.artifacts.Proposal(child.ID); proposalErr == nil {
					if meaningful, titleErr := pullRequestTitle(string(proposal)); titleErr == nil {
						label = meaningful
					}
				}
				if strings.HasPrefix(child.PRRef, "https://") {
					fmt.Fprintf(&body, "  - [%s](%s)\n", label, child.PRRef)
				} else {
					fmt.Fprintf(&body, "  - %s: %s\n", label, child.PRRef)
				}
			}
		}
		body.WriteString("- The assembled diff passed the acceptance roundtable.\n- The documentation diff passed the documentation roundtable.\n- Final-branch CI runs on this PR and must be checked by the human reviewer.\n")

		body.WriteString("\n## Human review boundary\n\n")
		body.WriteString("This PR is intentionally a draft. The autonomous workflow stops here and must not mark it ready, approve it, or merge it. A human must review the request, diff, and final CI, then explicitly mark the PR ready and decide whether to merge.\n")
	} else {
		body.WriteString("\n## Verification and integration boundary\n\n")
		body.WriteString("This slice may be merged automatically only into its parent `aimee/feat/...` branch after the configured review and CI gates pass. It must never target or merge the repository default branch.\n")
	}

	body.WriteString("\n<details>\n<summary>Workflow trace</summary>\n\n")
	if path := reviewProposalPath(item); path != "" {
		fmt.Fprintf(&body, "- Proposal: `%s`\n", path)
	}
	fmt.Fprintf(&body, "- Workflow: `%s`", item.WorkflowName)
	if item.WorkflowVersion != "" {
		fmt.Fprintf(&body, " (`%s`)", item.WorkflowVersion)
	}
	fmt.Fprintf(&body, "\n- Work item: `%s`\n- Branches: `%s` → `%s`\n\n</details>\n", item.ID, head, base)

	body.WriteString("\n<details>\n<summary>Original request</summary>\n\n")
	body.WriteString(boundedMarkdown(redactPullRequestMarkdown(req.Proposal), maxRequestBodyBytes))
	body.WriteString("\n\n</details>\n")

	if draft {
		body.WriteString("\n<details>\n<summary>Approved implementation plan</summary>\n\n")
		body.WriteString(boundedMarkdown(redactPullRequestMarkdown(string(approvedPlan)), maxPlanBodyBytes))
		body.WriteString("\n\n</details>\n")
	}

	return PullRequestSpec{Title: title, Body: boundedMarkdown(body.String(), maxPullRequestBodyBytes), Draft: draft}, nil
}
