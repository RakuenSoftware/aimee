// Package attribution enforces the same attribution policy for CI and forge merges.
// Operator-approved historical identities are pinned below; all other checks remain strict.
package attribution


import (
	"context"
	"encoding/json"
	"fmt"
	"net/url"
	"strings"
)

// Get reads a repository-relative GitHub REST endpoint. Implementations must
// reject transport errors, non-2xx responses, and truncated response bodies.
type Get func(context.Context, string) ([]byte, error)

// List is Get that also returns the response's Link header, so a listing can
// follow its next-page cursor.
type List func(context.Context, string) ([]byte, string, error)

// Checker caches checked PRs only for this single admission attempt.
type Checker struct {
	Get        Get
	List       List
	Repository string
	Cache      *CatalogCache
	checked    map[int]bool
}

// successful admission, and is distinct from a recorded content/provenance deny.
type ExecutionError struct {
	Code    string
	Message string
}

func (e *ExecutionError) Error() string { return e.Message }

// PushBase resolves a new branch against the default branch's immutable merge
// base. Ordinary pushes retain their exact previous head; no ref name reaches
// CheckRange. Initial default-branch creation has no trustworthy prior base.
func (c *Checker) PushBase(ctx context.Context, before, head, defaultBranch, ref string, created bool) (string, error) {
	if !ValidSHA(head) {
		return "", &ExecutionError{"invalid_event_range", "attribution requires a full nonzero push head"}
	}
	if ValidSHA(before) {
		return before, nil
	}
	if before != strings.Repeat("0", len(head)) || !created || defaultBranch == "" || !strings.HasPrefix(ref, "refs/heads/") || len(ref) == len("refs/heads/") || ref == "refs/heads/"+defaultBranch {
		return "", &ExecutionError{"invalid_event_range", "attribution push has no verifiable previous base"}
	}
	raw, err := c.Get(ctx, "commits/"+url.PathEscape(defaultBranch))
	if err != nil {
		return "", err
	}
	var current struct {
		SHA string `json:"sha"`
	}
	if json.Unmarshal(raw, &current) != nil || !ValidSHA(current.SHA) {
		return "", fmt.Errorf("incomplete default branch attribution metadata")
	}
	raw, err = c.Get(ctx, "compare/"+current.SHA+"..."+head)
	if err != nil {
		return "", err
	}
	var comparison struct {
		MergeBase struct {
			SHA string `json:"sha"`
		} `json:"merge_base_commit"`
	}
	if json.Unmarshal(raw, &comparison) != nil || !ValidSHA(comparison.MergeBase.SHA) {
		return "", fmt.Errorf("incomplete new branch attribution merge base")
	}
	return comparison.MergeBase.SHA, nil
}

// Four exact historical Claude identities, approved by the owner on 2026-11-16.
var approvedHistoricalCommits = map[string]struct{ name, email string }{
	"e49d167eff391897c57a7a66c67c7b31ff7a9a30": {name: "Claude", email: "noreply@anthropic.com"},
	"460b49703eef42085f398bd393d717f378014a25": {name: "Claude", email: "noreply@anthropic.com"},
	"9faf244283e9421b3503d861732f5875597f83bb": {name: "Claude", email: "noreply@anthropic.com"},
	"2c18a5309bd1506622149658e9d3390d0c0fecc5": {name: "Claude", email: "noreply@anthropic.com"},
}

func (c *Checker) checkCommit(entry commit) error {
	original := entry.check()
	approved, ok := approvedHistoricalCommits[entry.SHA]
	if !ok || c.Repository != "RakuenSoftware/aimee" || entry.Commit == nil {
		return original
	}
	for _, who := range []*identity{entry.Commit.Author, entry.Commit.Committer} {
		if who == nil || who.Name == nil || who.Email == nil || *who.Name != approved.name || *who.Email != approved.email {
			if original != nil {
				return original
			}
			return fmt.Errorf("commit %s historical identity changed", entry.SHA)
		}
	}
	clean := entry
	copy := *entry.Commit
	clean.Commit = &copy
	name, email := "Historical operator-approved identity", "historical@example.invalid"
	clean.Commit.Author = &identity{Name: &name, Email: &email}
	clean.Commit.Committer = &identity{Name: &name, Email: &email}
	return clean.check()
}

// CheckRange checks every incoming commit and every PR GitHub associates with
// it, including closed/merged PRs. An empty child commit or replacement PR does
// not erase an ancestor's provenance. Pagination/schema failures are denials.
func (c *Checker) CheckRange(ctx context.Context, base, head string) error {
	if !ValidSHA(base) || !ValidSHA(head) {
		return &ExecutionError{"invalid_event_range", "attribution requires full nonzero base/head SHAs"}
	}
	seen := make(map[string]bool)
	total := -1
	for page := 1; page <= 10000; page++ {
		raw, err := c.Get(ctx, fmt.Sprintf("compare/%s...%s?per_page=100&page=%d", base, head, page))
		if err != nil {
			return err
		}
		var result struct {
			Total   *int     `json:"total_commits"`
			Commits []commit `json:"commits"`
		}
		if json.Unmarshal(raw, &result) != nil || result.Total == nil || *result.Total < 0 || result.Commits == nil {
			return fmt.Errorf("incomplete attribution comparison")
		}
		if total == -1 {
			total = *result.Total
		}
		if *result.Total != total || len(result.Commits) > 100 {
			return fmt.Errorf("inconsistent attribution comparison")
		}
		for _, entry := range result.Commits {
			if seen[entry.SHA] {
				return fmt.Errorf("duplicate commit in attribution comparison")
			}
			if err := c.checkCommit(entry); err != nil {
				return err
			}
			seen[entry.SHA] = true
			if err := c.associated(ctx, entry.SHA); err != nil {
				return err
			}
			if err := c.history(ctx, entry.SHA, base); err != nil {
				return err
			}
		}
		if len(seen) == total {
			return c.catalog(ctx, seen)
		}
		if len(result.Commits) == 0 || len(seen) > total {
			return fmt.Errorf("truncated attribution comparison")
		}
	}
	return fmt.Errorf("attribution comparison exceeds pagination limit")
}

func (c *Checker) associated(ctx context.Context, sha string) error {
	seen := make(map[int]bool)
	for page := 1; page <= 10000; page++ {
		raw, err := c.Get(ctx, fmt.Sprintf("commits/%s/pulls?per_page=100&page=%d", sha, page))
		if err != nil {
			return err
		}
		var pulls []struct {
			Number int `json:"number"`
		}
		if json.Unmarshal(raw, &pulls) != nil || pulls == nil || len(pulls) > 100 {
			return fmt.Errorf("incomplete associated PR metadata for %s", sha)
		}
		for _, pull := range pulls {
			if pull.Number <= 0 || seen[pull.Number] {
				return fmt.Errorf("invalid/duplicate associated PR metadata for %s", sha)
			}
			seen[pull.Number] = true
			if err := c.issue(ctx, pull.Number); err != nil {
				return err
			}
		}
		if len(pulls) < 100 {
			return nil
		}
	}
	return fmt.Errorf("associated PRs exceed pagination limit")
}

// CheckPull returns the verified immutable head for the merge's sha guard.
// Re-read the PR after traversal so a moved base/head cannot reuse the result.
func (c *Checker) CheckPull(ctx context.Context, number int, expected string) (string, error) {
	if number <= 0 {
		return "", fmt.Errorf("positive PR number is required")
	}
	c.checked = nil
	read := func() (string, string, error) {
		raw, err := c.Get(ctx, fmt.Sprintf("pulls/%d", number))
		if err != nil {
			return "", "", err
		}
		var pull struct {
			Number int `json:"number"`
			Head   struct {
				SHA string `json:"sha"`
			} `json:"head"`
			Base struct {
				SHA string `json:"sha"`
			} `json:"base"`
		}
		if json.Unmarshal(raw, &pull) != nil || pull.Number != number || !ValidSHA(pull.Head.SHA) || !ValidSHA(pull.Base.SHA) {
			return "", "", fmt.Errorf("incomplete PR base/head metadata")
		}
		return pull.Base.SHA, pull.Head.SHA, nil
	}
	base, head, err := read()
	if err != nil {
		return "", err
	}
	if expected != "" && head != expected {
		return "", fmt.Errorf("PR head moved since admission")
	}
	if err := c.issue(ctx, number); err != nil {
		return "", err
	}
	if err := c.CheckRange(ctx, base, head); err != nil {
		return "", err
	}
	latestBase, latestHead, err := read()
	if err != nil {
		return "", err
	}
	if latestBase != base || latestHead != head {
		return "", fmt.Errorf("PR base/head moved during attribution verification")
	}
	// Title/body can be edited while the history traversal is running. Do not
	// reuse the admission-start snapshot for the final merge decision.
	delete(c.checked, number)
	if err := c.issue(ctx, number); err != nil {
		return "", err
	}
	return head, nil
}
