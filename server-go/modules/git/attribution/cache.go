package attribution

import (
	"context"
	"encoding/json"
	"fmt"
	"net/url"
	"sync"
	"time"
)

const incrementalCatalogPath = "issues?state=all&filter=all&sort=updated&direction=asc&per_page=100"

type rejectedPullEntry struct {
	number    int
	reason    error
	headMerge map[string]bool
	commits   map[string]bool
}

type repoCatalogState struct {
	watermark time.Time
	rejected  map[int]*rejectedPullEntry
}

// CatalogCache caches per-repository PR attribution catalog state across
// merges so a large repository does not re-walk thousands of historical issues
// on every merge. Subsequent merges query only issues updated since the cached
// watermark (minus a small overlap for clock/second-granularity safety).
type CatalogCache struct {
	mu    sync.Mutex
	repos map[string]*repoCatalogState
}

// NewCatalogCache creates an empty in-memory CatalogCache.
func NewCatalogCache() *CatalogCache {
	return &CatalogCache{repos: make(map[string]*repoCatalogState)}
}

func (cc *CatalogCache) snapshot(repo string) (time.Time, map[int]*rejectedPullEntry) {
	cc.mu.Lock()
	defer cc.mu.Unlock()
	state := cc.repos[repo]
	if state == nil {
		return time.Time{}, nil
	}
	copied := make(map[int]*rejectedPullEntry, len(state.rejected))
	for k, v := range state.rejected {
		copied[k] = v
	}
	return state.watermark, copied
}

func (cc *CatalogCache) commit(repo string, watermark time.Time, rejected map[int]*rejectedPullEntry) {
	if watermark.IsZero() {
		return
	}
	cc.mu.Lock()
	defer cc.mu.Unlock()
	if cc.repos == nil {
		cc.repos = make(map[string]*repoCatalogState)
	}
	copied := make(map[int]*rejectedPullEntry, len(rejected))
	for k, v := range rejected {
		copied[k] = v
	}
	cc.repos[repo] = &repoCatalogState{watermark: watermark, rejected: copied}
}

func (c *Checker) collectRejectedPull(ctx context.Context, number int, reason error) (*rejectedPullEntry, error) {
	raw, err := c.Get(ctx, fmt.Sprintf("pulls/%d", number))
	if err != nil {
		return nil, err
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
		return nil, fmt.Errorf("cannot completely verify rejected PR #%d commit inventory", number)
	}
	var mergeSHA *string
	if json.Unmarshal(pull.MergeSHA, &mergeSHA) != nil || mergeSHA != nil && !ValidSHA(*mergeSHA) {
		return nil, fmt.Errorf("invalid rejected PR merge result")
	}
	entry := &rejectedPullEntry{
		number:    number,
		reason:    reason,
		headMerge: map[string]bool{pull.Head.SHA: true},
		commits:   make(map[string]bool, *pull.Commits),
	}
	if mergeSHA != nil {
		entry.headMerge[*mergeSHA] = true
	}
	for page := 1; page <= 10000; page++ {
		raw, err := c.Get(ctx, fmt.Sprintf("compare/%s...%s?per_page=100&page=%d", pull.Base.SHA, pull.Head.SHA, page))
		if err != nil {
			return nil, err
		}
		var comparison struct {
			Total   *int `json:"total_commits"`
			Commits []struct {
				SHA string `json:"sha"`
			} `json:"commits"`
		}
		if json.Unmarshal(raw, &comparison) != nil || comparison.Total == nil || *comparison.Total != *pull.Commits || comparison.Commits == nil || len(comparison.Commits) > 100 {
			return nil, fmt.Errorf("incomplete rejected PR #%d commit comparison", number)
		}
		for _, item := range comparison.Commits {
			if !ValidSHA(item.SHA) || entry.commits[item.SHA] {
				return nil, fmt.Errorf("invalid/duplicate rejected PR commit")
			}
			entry.commits[item.SHA] = true
		}
		if len(entry.commits) == *pull.Commits {
			return entry, nil
		}
		if len(comparison.Commits) == 0 || len(entry.commits) > *pull.Commits {
			return nil, fmt.Errorf("truncated rejected PR #%d commit inventory", number)
		}
	}
	return nil, fmt.Errorf("rejected PR #%d exceeds comparison pagination limit", number)
}

func (e *rejectedPullEntry) matchIncoming(incoming map[string]bool) error {
	for sha := range incoming {
		if e.headMerge[sha] {
			return fmt.Errorf("incoming head/merge result belongs to rejected PR #%d: %w", e.number, e.reason)
		}
		if e.commits[sha] {
			return fmt.Errorf("incoming commit %s belongs to rejected PR #%d: %w", sha, e.number, e.reason)
		}
	}
	return nil
}

func (c *Checker) catalogCached(ctx context.Context, incoming map[string]bool) error {
	watermark, cachedRejected := c.Cache.snapshot(c.Repository)
	merged := make(map[int]*rejectedPullEntry, len(cachedRejected))
	for k, v := range cachedRejected {
		merged[k] = v
	}

	basePath := incrementalCatalogPath
	incremental := !watermark.IsZero()
	if incremental {
		since := watermark.Add(-2 * time.Second).UTC().Format(time.RFC3339)
		basePath = incrementalCatalogPath + "&since=" + url.QueryEscape(since)
	}

	var (
		mu       sync.Mutex
		failures []error
	)
	limit := make(chan struct{}, 8)
	fail := func(err error) {
		mu.Lock()
		failures = append(failures, err)
		mu.Unlock()
	}
	finish := func(walkComplete bool, maxUpdated time.Time) error {
		judged := make(chan error, len(failures))
		for _, err := range failures {
			judged <- err
		}
		close(judged)
		if err := catalogFailure(judged); err != nil {
			return err
		}
		if walkComplete {
			if maxUpdated.After(watermark) {
				watermark = maxUpdated
			}
			c.Cache.commit(c.Repository, watermark, merged)
		}
		for _, entry := range merged {
			if err := entry.matchIncoming(incoming); err != nil {
				return err
			}
		}
		return nil
	}

	seen := make(map[int]bool)
	maxUpdated := watermark
	path := basePath
	for page := 1; page <= 10000; page++ {
		raw, link, err := c.List(ctx, path)
		if err != nil {
			fail(err)
			return finish(false, maxUpdated)
		}
		var issues []json.RawMessage
		if json.Unmarshal(raw, &issues) != nil || issues == nil || len(issues) > 100 {
			fail(fmt.Errorf("incomplete PR attribution catalog"))
			return finish(false, maxUpdated)
		}
		var pageWG sync.WaitGroup
		pageMax := maxUpdated
		pageErrsBefore := len(failures)
		for _, rawIssue := range issues {
			var issue struct {
				Number    int             `json:"number"`
				Pull      json.RawMessage `json:"pull_request"`
				UpdatedAt string          `json:"updated_at"`
			}
			if json.Unmarshal(rawIssue, &issue) != nil || issue.Number <= 0 || seen[issue.Number] {
				fail(fmt.Errorf("invalid/duplicate attribution catalog entry"))
				continue
			}
			seen[issue.Number] = true
			if issue.UpdatedAt != "" {
				if ts, err := time.Parse(time.RFC3339, issue.UpdatedAt); err == nil && ts.After(pageMax) {
					pageMax = ts
				}
			}
			if len(issue.Pull) == 0 {
				continue
			}
			if string(issue.Pull) == "null" {
				fail(fmt.Errorf("malformed PR attribution catalog entry"))
				continue
			}
			if err := c.checkIssue(ctx, rawIssue, issue.Number); err != nil {
				limit <- struct{}{}
				pageWG.Add(1)
				go func(number int, reason error) {
					defer pageWG.Done()
					defer func() { <-limit }()
					entry, collectErr := c.collectRejectedPull(ctx, number, reason)
					if collectErr != nil {
						fail(collectErr)
						return
					}
					mu.Lock()
					merged[number] = entry
					mu.Unlock()
				}(issue.Number, err)
			} else {
				mu.Lock()
				delete(merged, issue.Number)
				mu.Unlock()
			}
		}
		pageWG.Wait()
		if pageMax.After(maxUpdated) {
			maxUpdated = pageMax
		}
		// Because pages walk in ascending updated_at order, checkpointing after
		// each clean page lets a cold walk on a large repository resume via since=
		// if a later page hits the request deadline.
		mu.Lock()
		pageClean := len(failures) == pageErrsBefore
		mu.Unlock()
		if pageClean && maxUpdated.After(watermark) {
			watermark = maxUpdated
			c.Cache.commit(c.Repository, watermark, merged)
		}
		cursor := nextCursor(link)
		if cursor == "" {
			if len(issues) == 100 && link == "" {
				fail(fmt.Errorf("incomplete PR attribution catalog: a full page named no next page"))
				return finish(false, maxUpdated)
			}
			return finish(true, maxUpdated)
		}
		path = basePath + "&after=" + url.QueryEscape(cursor)
	}
	fail(fmt.Errorf("PR attribution catalog exceeds pagination limit"))
	return finish(false, maxUpdated)
}
