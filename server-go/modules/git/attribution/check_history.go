package attribution

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"net/url"
	"regexp"
	"strconv"
	"strings"
	"sync"
	"time"

	"github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/jsonx"
)

const VerdictTitle = "Aimee attribution verdict v1"

var (
	histErrorLineRE      = regexp.MustCompile(`^\d{4}-\d\d-\d\dT[0-9:.]+Z ##\[error\]`)
	histExitCodeRE       = regexp.MustCompile(`^\d{4}-\d\d-\d\dT[0-9:.]+Z ##\[error\]Process completed with exit code 1\.\r?$`)
	histBodyAttrRE       = regexp.MustCompile(`^\d{4}-\d\d-\d\dT[0-9:.]+Z ##\[error\]PR #([1-9][0-9]*) body carries AI attribution\r?$`)
	histAppAttrRE        = regexp.MustCompile(`^\d{4}-\d\d-\d\dT[0-9:.]+Z ##\[error\]PR #([1-9][0-9]*) carries GitHub app attribution: ([a-zA-Z0-9_-]+) \(performed_via_github_app\)\r?$`)
	histDeniedAfterRE    = regexp.MustCompile(`^\d{4}-\d\d-\d\dT[0-9:.]+Z attribution denied after ([0-9a-z.µ]+) : (.+?)\r?$`)
	histPriorRejectionRE = regexp.MustCompile(`^commit ([0-9a-f]{40}(?:[0-9a-f]{24})?) has a recorded attribution rejection \(check ([1-9][0-9]*)\)$`)
	histPRAppReasonRE    = regexp.MustCompile(`^PR #([1-9][0-9]*) carries GitHub app attribution: [a-zA-Z0-9_-]+$`)
)

// Verdict is recorded as an ordinary Actions annotation belonging to the exact
// check run. It records evaluation outcome, never an admission override.
type Verdict struct {
	Version    int    `json:"version"`
	Repository string `json:"repository"`
	HeadSHA    string `json:"head_sha"`
	BaseSHA    string `json:"base_sha"`
	RunID      int64  `json:"run_id"`
	RunAttempt int    `json:"run_attempt"`
	Event      string `json:"event"`
	Outcome    string `json:"outcome"`
	Code       string `json:"code"`
}

func decodeVerdict(raw string, v *Verdict) bool {
	// encoding/json otherwise accepts duplicate keys; an ambiguous historical
	// verdict must never override the recorded failed check.
	keys := map[string]bool{}
	scan := json.NewDecoder(strings.NewReader(raw))
	token, err := scan.Token()
	if err != nil || token != json.Delim('{') {
		return false
	}
	for scan.More() {
		key, err := scan.Token()
		if err != nil {
			return false
		}
		name, ok := key.(string)
		if !ok || keys[name] {
			return false
		}
		keys[name] = true
		var value json.RawMessage
		if scan.Decode(&value) != nil || bytes.Equal(bytes.TrimSpace(value), []byte("null")) {
			return false
		}
	}
	if _, err := scan.Token(); err != nil || len(keys) != 9 {
		return false
	}
	return jsonx.DecodeStrict([]byte(raw), v) == nil
}

// Missing, ambiguous or unrecognised evidence remains a historical denial.
func (c *Checker) historicalFailureOutsideRange(ctx context.Context, sha, base string, id int64) bool {
	return c.historicalFailure(ctx, sha, base, id, make(map[int64]bool))
}

func (c *Checker) historicalFailure(ctx context.Context, sha, base string, id int64, seen map[int64]bool) bool {
	if seen[id] || len(seen) >= 32 {
		return false
	}
	seen[id] = true

	if c.Repository == "" {
		return false
	}
	raw, err := c.Get(ctx, fmt.Sprintf("check-runs/%d", id))
	if err != nil {
		return false
	}
	var check struct {
		ID   int64  `json:"id"`
		Head string `json:"head_sha"`
		Name string `json:"name"`
		App  struct {
			Slug string `json:"slug"`
		} `json:"app"`
	}
	if json.Unmarshal(raw, &check) != nil || check.ID != id || check.Head != sha || check.Name != "no-coauthor-trailers" || check.App.Slug != "github-actions" {
		return false
	}
	raw, err = c.Get(ctx, fmt.Sprintf("actions/jobs/%d", id))
	if err != nil {
		return false
	}
	var job struct {
		ID         int64  `json:"id"`
		RunID      int64  `json:"run_id"`
		Attempt    int    `json:"run_attempt"`
		Head       string `json:"head_sha"`
		CheckURL   string `json:"check_run_url"`
		Name       string `json:"name"`
		Status     string `json:"status"`
		Conclusion string `json:"conclusion"`
		Steps      []struct {
			Name       string `json:"name"`
			Conclusion string `json:"conclusion"`
		} `json:"steps"`
	}
	if json.Unmarshal(raw, &job) != nil || job.ID != id || job.RunID <= 0 || job.Attempt <= 0 || job.Head != sha || job.Name != check.Name || job.Status != "completed" || job.Conclusion != "failure" || job.CheckURL != fmt.Sprintf("https://api.github.com/repos/%s/check-runs/%d", c.Repository, id) {
		return false
	}
	raw, err = c.Get(ctx, fmt.Sprintf("actions/runs/%d", job.RunID))
	if err != nil {
		return false
	}
	var run struct {
		ID         int64  `json:"id"`
		Head       string `json:"head_sha"`
		Event      string `json:"event"`
		Path       string `json:"path"`
		Repository struct {
			FullName string `json:"full_name"`
		} `json:"repository"`
	}
	if json.Unmarshal(raw, &run) != nil || run.ID != job.RunID || run.Head != sha || run.Repository.FullName != c.Repository || (run.Path != ".github/workflows/pr-attribution.yml" && run.Path != ".github/workflows/attribution.yml" && run.Path != ".github/workflows/ci.yml") {
		return false
	}
	var verdict *Verdict
	for page := 1; page <= 100; page++ {
		raw, err = c.Get(ctx, fmt.Sprintf("check-runs/%d/annotations?per_page=100&page=%d", id, page))
		if err != nil {
			return false
		}
		var annotations []struct {
			Title   string `json:"title"`
			Message string `json:"message"`
		}
		if json.Unmarshal(raw, &annotations) != nil || annotations == nil || len(annotations) > 100 {
			return false
		}
		for _, a := range annotations {
			if a.Title != VerdictTitle {
				continue
			}
			if verdict != nil {
				return false
			}
			var v Verdict
			if !decodeVerdict(a.Message, &v) || v.Version != 1 || v.Repository != c.Repository || v.HeadSHA != sha || v.RunID != job.RunID || v.RunAttempt != job.Attempt || v.Event != run.Event ||
				(v.BaseSHA != "" && !ValidSHA(v.BaseSHA) && v.BaseSHA != strings.Repeat("0", len(sha))) {
				return false
			}
			verdict = &v
		}
		if len(annotations) < 100 {
			break
		}
		if page == 100 {
			return false
		}
	}
	if verdict != nil {
		if verdict.Outcome == "execution_error" {
			return verdict.Code == "api_read" || verdict.Code == "invalid_event_range" && run.Event == "push"
		}
		if verdict.Outcome != "denied" || verdict.Code != "policy_denied_or_unknown" {
			return false
		}
	}
	// Legacy diagnostics remain immutable. Only an explicit input failure or
	// a fully identified rejected PR already contained in the accepted base
	// can be outside this range; unknown causes remain historical denials.
	raw, err = c.Get(ctx, fmt.Sprintf("actions/jobs/%d/logs", id))
	if err != nil {
		return false
	}
	// The old CI shell gate used an Actions error, before structured verdicts.
	// Accept only an unambiguous app-badge rejection for an explicitly approved
	// historical PR; prove this assessed head predates the original release cut.
	if run.Path == ".github/workflows/ci.yml" || verdict == nil && !strings.Contains(string(raw), "attribution denied after") {
		if verdict != nil || !c.ancestor(ctx, sha, "582fa11b4e7bc55322c770d76b6aef13ad58d0aa") {
			return false
		}
		clean := map[string]bool{}
		for _, step := range job.Steps {
			if step.Conclusion == "success" {
				clean[step.Name] = true
			}
		}
		if !clean["Reject AI author and committer identities in new commits"] || !clean["Reject AI co-authorship trailers in new commits"] {
			return false
		}
		count, exits, bodies, number, reason := 0, 0, 0, 0, ""
		for _, line := range strings.Split(string(raw), "\n") {
			if !histErrorLineRE.MatchString(line) {
				continue
			}
			// The runner emits one termination annotation after the actual error.
			if histExitCodeRE.MatchString(line) {
				if count != 1 || exits != 0 {
					return false
				}
				exits++
				continue
			}
			if exits != 0 {
				return false
			}
			// Some old shell gates reported the badge and a body footer separately.
			// The live body must now pass the ordinary validator in the approved
			// historical identity check; no stale/unknown content deny is waived.
			body := histBodyAttrRE.FindStringSubmatch(line)
			if len(body) == 2 {
				subject, _ := strconv.Atoi(body[1])
				if count != 1 || bodies != 0 || subject != number {
					return false
				}
				bodies++
				continue
			}
			count++
			match := histAppAttrRE.FindStringSubmatch(line)
			if len(match) != 3 {
				return false
			}
			number, _ = strconv.Atoi(match[1])
			reason = fmt.Sprintf("PR #%d carries GitHub app attribution: %s", number, match[2])
		}
		return count == 1 && exits == 1 && c.approvedHistoricalRejection(ctx, number, reason, sha)
	}
	failures := 0
	reason := ""
	for _, line := range strings.Split(string(raw), "\n") {
		if !strings.Contains(line, "attribution denied after") {
			continue
		}
		failures++
		match := histDeniedAfterRE.FindStringSubmatch(line)
		if len(match) != 3 {
			return false
		}
		if elapsed, err := time.ParseDuration(match[1]); err != nil || elapsed < 0 {
			return false
		}
		reason = match[2]
	}
	if failures != 1 {
		return false
	}
	if verdict == nil && run.Event == "push" && reason == "attribution requires full nonzero base/head SHAs" {
		return true
	}
	// A later failed run can merely report an earlier failed check. Follow
	// that exact immutable evidence chain instead of creating a new subject.
	prior := histPriorRejectionRE.FindStringSubmatch(reason)
	if len(prior) == 3 {
		previous, err := strconv.ParseInt(prior[2], 10, 64)
		if err != nil || !ValidSHA(prior[1]) || prior[1] != sha && !c.ancestor(ctx, prior[1], sha) {
			return false
		}
		return c.historicalFailure(ctx, prior[1], base, previous, seen)
	}
	subject := histPRAppReasonRE.FindStringSubmatch(reason)
	if len(subject) != 2 {
		return false
	}
	number, err := strconv.Atoi(subject[1])
	if err != nil {
		return false
	}
	if c.approvedHistoricalRejection(ctx, number, reason, sha) {
		return true
	}
	return c.rejectedSubjectInBase(ctx, number, reason, sha, base)

}

// Revalidate the exact live identity and rejected subject; never erase an
// unknown historical cause or admit content merely because a rerun passed.
func (c *Checker) approvedHistoricalRejection(ctx context.Context, number int, reason, oldHead string) bool {
	raw, err := c.Get(ctx, fmt.Sprintf("issues/%d", number))
	if err != nil || !c.approvedHistoricalIssue(ctx, raw, number) {
		return false
	}
	denied := CheckIssue(raw, number)
	if denied == nil || denied.Error() != reason {
		return false
	}
	approved := approvedHistoricalPulls[number]
	source := approved.head
	if approved.merged {
		source = approved.merge
	}
	// A PR may have advanced after its failed badge check. The approved final
	// head also pins every earlier assessed revision in that same ancestry.
	return c.ancestor(ctx, source, oldHead) || c.ancestor(ctx, oldHead, approved.head)
}

func (c *Checker) ancestor(ctx context.Context, ancestor, head string) bool {
	if !ValidSHA(ancestor) || !ValidSHA(head) {
		return false
	}
	raw, err := c.Get(ctx, "compare/"+ancestor+"..."+head)
	if err != nil {
		return false
	}
	var comparison struct {
		Status string `json:"status"`
		Base   struct {
			SHA string `json:"sha"`
		} `json:"base_commit"`
		MergeBase struct {
			SHA string `json:"sha"`
		} `json:"merge_base_commit"`
	}
	return json.Unmarshal(raw, &comparison) == nil && (comparison.Status == "ahead" || comparison.Status == "identical") && comparison.Base.SHA == ancestor && comparison.MergeBase.SHA == ancestor
}

func (c *Checker) rejectedSubjectInBase(ctx context.Context, number int, reason, oldHead, base string) bool {
	raw, err := c.Get(ctx, fmt.Sprintf("issues/%d", number))
	if err != nil {
		return false
	}
	if denied := CheckIssue(raw, number); denied == nil || denied.Error() != reason {
		return false
	}
	raw, err = c.Get(ctx, fmt.Sprintf("pulls/%d", number))
	if err != nil {
		return false
	}
	var pull struct {
		Number   int    `json:"number"`
		Merged   bool   `json:"merged"`
		State    string `json:"state"`
		MergeSHA string `json:"merge_commit_sha"`
		Head     struct {
			SHA string `json:"sha"`
		} `json:"head"`
	}
	if json.Unmarshal(raw, &pull) != nil || pull.Number != number || !pull.Merged || pull.State != "closed" || !ValidSHA(pull.MergeSHA) || !ValidSHA(pull.Head.SHA) {
		return false
	}
	// Both the original PR head and its actual merge result must be in the
	// current accepted base. The historical assessed head must contain that
	// result too. No historical content deny is relabelled as successful.
	return c.ancestor(ctx, pull.Head.SHA, pull.MergeSHA) && c.ancestor(ctx, pull.MergeSHA, oldHead) && c.ancestor(ctx, pull.Head.SHA, base) && c.ancestor(ctx, pull.MergeSHA, base)
}


// GitHub's commit/pulls endpoint omits closed unmerged PRs and, once a
// commit reaches the default branch, can report only the PR that introduced it.
// Walk the issue catalog too: replacement/closed PRs must not erase provenance.
func (c *Checker) catalog(ctx context.Context, incoming map[string]bool) error {
	if len(incoming) == 0 {
		return nil
	}
	if c.List == nil {
		return &ExecutionError{Code: "api_read", Message: "the PR attribution catalog needs a cursor-paged listing"}
	}
	if c.Cache != nil && c.Repository != "" {
		return c.catalogCached(ctx, incoming)
	}
	// Bound concurrent evidence reads so repository history does not turn a
	// merge admission into hundreds of serial network round trips. They run
	// across pages: the walk reads the next page while earlier pages' rejected
	// PRs are examined, and every failure is judged together at the end.
	var (
		pending  sync.WaitGroup
		mu       sync.Mutex
		failures []error
	)
	limit := make(chan struct{}, 8)
	fail := func(err error) {
		mu.Lock()
		failures = append(failures, err)
		mu.Unlock()
	}
	finish := func() error {
		pending.Wait()
		judged := make(chan error, len(failures))
		for _, err := range failures {
			judged <- err
		}
		close(judged)
		return catalogFailure(judged)
	}
	seen := make(map[int]bool)
	path := catalogPath
	for page := 1; page <= 10000; page++ {
		raw, link, err := c.List(ctx, path)
		if err != nil {
			fail(err)
			return finish()
		}
		var issues []json.RawMessage
		if json.Unmarshal(raw, &issues) != nil || issues == nil || len(issues) > 100 {
			fail(fmt.Errorf("incomplete PR attribution catalog"))
			return finish()
		}
		for _, rawIssue := range issues {
			var issue struct {
				Number int             `json:"number"`
				Pull   json.RawMessage `json:"pull_request"`
			}
			if json.Unmarshal(rawIssue, &issue) != nil || issue.Number <= 0 || seen[issue.Number] {
				fail(fmt.Errorf("invalid/duplicate attribution catalog entry"))
				continue
			}
			seen[issue.Number] = true
			if len(issue.Pull) == 0 {
				continue
			} // ordinary issues are not PR provenance
			if string(issue.Pull) == "null" {
				fail(fmt.Errorf("malformed PR attribution catalog entry"))
				continue
			}
			if err := c.checkIssue(ctx, rawIssue, issue.Number); err != nil {
				// A malformed catalog entry is not permission to skip this PR.
				// Examine all of its commits, with no exceptions for old SHAs.
				select {
				case limit <- struct{}{}:
				case <-ctx.Done():
					fail(ctx.Err())
					return finish()
				}
				pending.Add(1)
				go func(number int, reason error) {
					defer pending.Done()
					defer func() { <-limit }()
					if matchErr := c.rejectedPull(ctx, number, incoming, reason); matchErr != nil {
						fail(matchErr)
					}
				}(issue.Number, err)
			}
		}
		cursor := nextCursor(link)
		if cursor == "" {
			// GitHub sends a Link header on every page of a listing that has
			// more than one. A full page without one is a lost header, not
			// the end of the catalog.
			if len(issues) == 100 && link == "" {
				fail(fmt.Errorf("incomplete PR attribution catalog: a full page named no next page"))
			}
			return finish()
		}
		path = catalogPath + "&after=" + url.QueryEscape(cursor)
	}
	fail(fmt.Errorf("PR attribution catalog exceeds pagination limit"))
	return finish()
}

// Concurrent evidence failures must not hide a content/unknown denial that
// was also observed. Only an execution-only result can be labelled as such.
func catalogFailure(failures <-chan error) error {
	var execution error
	for err := range failures {
		if err == nil {
			continue
		}
		var transient *ExecutionError
		if !errors.As(err, &transient) {
			return err
		}
		if execution == nil {
			execution = err
		}
	}
	return execution
}

type rejectedPullSummary struct {
	commits  int
	baseSHA  string
	headSHA  string
	mergeSHA *string
}

func (c *Checker) fetchRejectedPullSummary(ctx context.Context, number int) (rejectedPullSummary, error) {
	raw, err := c.Get(ctx, fmt.Sprintf("pulls/%d", number))
	if err != nil {
		return rejectedPullSummary{}, err
	}
	var pull struct {
		Number   int             `json:"number"`
		Commits  *int            `json:"commits"`
		MergeSHA json.RawMessage `json:"merge_commit_sha"`
		Head     struct {
			SHA string `json:"sha"`
		} `json:"head"`
		Base struct {
			SHA string `json:"sha"`
		} `json:"base"`
	}
	if json.Unmarshal(raw, &pull) != nil || pull.Number != number || pull.Commits == nil || *pull.Commits < 0 || !ValidSHA(pull.Base.SHA) || !ValidSHA(pull.Head.SHA) || len(pull.MergeSHA) == 0 {
		return rejectedPullSummary{}, fmt.Errorf("cannot completely verify rejected PR #%d commit inventory", number)
	}
	// Squashing/rebasing into an intermediate branch can replace the child
	// commit IDs. The original PR's recorded merge result remains provenance.
	var mergeSHA *string
	if json.Unmarshal(pull.MergeSHA, &mergeSHA) != nil || mergeSHA != nil && !ValidSHA(*mergeSHA) {
		return rejectedPullSummary{}, fmt.Errorf("invalid rejected PR merge result")
	}
	return rejectedPullSummary{
		commits:  *pull.Commits,
		baseSHA:  pull.Base.SHA,
		headSHA:  pull.Head.SHA,
		mergeSHA: mergeSHA,
	}, nil
}

// walkRejectedPullCommits streams the immutable base/head comparison for a
// rejected PR, verifying completeness and uniqueness across all pages.
// /pulls/{number}/commits stops at 250 entries even with pagination; compare
// reports a total and supports all pages.
func (c *Checker) walkRejectedPullCommits(ctx context.Context, number int, pull rejectedPullSummary, seen map[string]bool, onCommit func(string) error) error {
	for page := 1; page <= 10000; page++ {
		raw, err := c.Get(ctx, fmt.Sprintf("compare/%s...%s?per_page=100&page=%d", pull.baseSHA, pull.headSHA, page))
		if err != nil {
			return err
		}
		var comparison struct {
			Total   *int `json:"total_commits"`
			Commits []struct {
				SHA string `json:"sha"`
			} `json:"commits"`
		}
		if json.Unmarshal(raw, &comparison) != nil || comparison.Total == nil || *comparison.Total != pull.commits || comparison.Commits == nil || len(comparison.Commits) > 100 {
			return fmt.Errorf("incomplete rejected PR #%d commit comparison", number)
		}
		for _, entry := range comparison.Commits {
			if !ValidSHA(entry.SHA) || seen[entry.SHA] {
				return fmt.Errorf("invalid/duplicate rejected PR commit")
			}
			seen[entry.SHA] = true
			if onCommit != nil {
				if err := onCommit(entry.SHA); err != nil {
					return err
				}
			}
		}
		if len(seen) == pull.commits {
			return nil
		}
		if len(comparison.Commits) == 0 || len(seen) > pull.commits {
			return fmt.Errorf("truncated rejected PR #%d commit inventory", number)
		}
	}
	return fmt.Errorf("rejected PR #%d exceeds comparison pagination limit", number)
}

func (c *Checker) rejectedPull(ctx context.Context, number int, incoming map[string]bool, reason error) error {
	pull, err := c.fetchRejectedPullSummary(ctx, number)
	if err != nil {
		return err
	}
	if incoming[pull.headSHA] || pull.mergeSHA != nil && incoming[*pull.mergeSHA] {
		return fmt.Errorf("incoming head/merge result belongs to rejected PR #%d: %w", number, reason)
	}
	seen := make(map[string]bool, pull.commits)
	return c.walkRejectedPullCommits(ctx, number, pull, seen, func(sha string) error {
		if incoming[sha] {
			return fmt.Errorf("incoming commit %s belongs to rejected PR #%d: %w", sha, number, reason)
		}
		return nil
	})
}

// A new head must not launder an observed attribution failure on an ancestor.
// Success on a replacement PR or rerun does not erase that recorded failure.
func (c *Checker) history(ctx context.Context, sha, base string) error {
	seen := make(map[int64]bool)
	total := -1
	for page := 1; page <= 10000; page++ {
		raw, err := c.Get(ctx, fmt.Sprintf("commits/%s/check-runs?filter=all&per_page=100&page=%d", sha, page))
		if err != nil {
			return err
		}
		var runs struct {
			Total *int `json:"total_count"`
			Runs  []struct {
				ID         int64   `json:"id"`
				Name       string  `json:"name"`
				Status     string  `json:"status"`
				Conclusion *string `json:"conclusion"`
			} `json:"check_runs"`
		}
		if json.Unmarshal(raw, &runs) != nil || runs.Total == nil || *runs.Total < 0 || runs.Runs == nil || len(runs.Runs) > 100 {
			return fmt.Errorf("incomplete attribution check history")
		}
		if total == -1 {
			total = *runs.Total
		}
		if total != *runs.Total {
			return fmt.Errorf("attribution check history changed; retry verification")
		}
		for _, run := range runs.Runs {
			if run.ID <= 0 || run.Name == "" || seen[run.ID] {
				return fmt.Errorf("invalid/duplicate attribution check history")
			}
			seen[run.ID] = true
			if run.Name == "no-coauthor-trailers" && run.Conclusion != nil && (*run.Conclusion == "failure" || *run.Conclusion == "timed_out" || *run.Conclusion == "action_required" || *run.Conclusion == "stale") {
				var evidenceError error
				scoped := *c
				scoped.Get = func(ctx context.Context, path string) ([]byte, error) {
					raw, err := c.Get(ctx, path)
					if err != nil && evidenceError == nil {
						evidenceError = err
					}
					return raw, err
				}
				outside := scoped.historicalFailureOutsideRange(ctx, sha, base, run.ID)
				if evidenceError != nil {
					return fmt.Errorf("historical attribution evidence unavailable: %w", evidenceError)
				}
				if !outside {
					return fmt.Errorf("commit %s has a recorded attribution rejection (check %d)", sha, run.ID)
				}
			}
		}
		if len(seen) == total {
			return nil
		}
		if len(runs.Runs) == 0 || len(seen) > total {
			return fmt.Errorf("truncated attribution check history")
		}
	}
	return fmt.Errorf("attribution check history exceeds pagination limit")
}
