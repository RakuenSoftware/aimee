package attribution

import (
	"context"
	"encoding/json"
	"fmt"
	"strings"
	"testing"
)

func TestCatalogCacheIncrementalWalkAndRejection(t *testing.T) {
	t.Parallel()
	baseSHA := strings.Repeat("a", 40)
	badSHA := strings.Repeat("b", 40)
	goodSHA := strings.Repeat("c", 40)
	newBadSHA := strings.Repeat("d", 40)

	cache := NewCatalogCache()
	var seenPaths []string
	phase := 1

	listFn := func(ctx context.Context, path string) ([]byte, string, error) {
		seenPaths = append(seenPaths, path)
		if phase == 1 {
			if path != incrementalCatalogPath {
				return nil, "", fmt.Errorf("unexpected cold path: %s", path)
			}
			issues := []map[string]any{
				{
					"number":                   10,
					"title":                    "Clean PR",
					"body":                     "ok",
					"performed_via_github_app": nil,
					"pull_request":             map[string]any{"url": "https://api.github.com/repos/o/r/pulls/10"},
					"updated_at":               "2026-12-10T10:00:00Z",
				},
				{
					"number":                   11,
					"title":                    "Bad PR",
					"body":                     "Co-Authored-By: Claude <noreply@anthropic.com>",
					"performed_via_github_app": nil,
					"pull_request":             map[string]any{"url": "https://api.github.com/repos/o/r/pulls/11"},
					"updated_at":               "2026-12-10T10:05:00Z",
				},
			}
			raw, _ := json.Marshal(issues)
			return raw, "", nil
		}
		if !strings.HasPrefix(path, incrementalCatalogPath+"&since=") {
			return nil, "", fmt.Errorf("expected incremental since= query, got: %s", path)
		}
		if phase == 2 {
			return []byte("[]"), "", nil
		}
		issues := []map[string]any{
			{
				"number":                   12,
				"title":                    "New Bad PR",
				"body":                     "Generated with [Claude Code](https://claude.ai)",
				"performed_via_github_app": nil,
				"pull_request":             map[string]any{"url": "https://api.github.com/repos/o/r/pulls/12"},
				"updated_at":               "2026-12-10T10:10:00Z",
			},
		}
		raw, _ := json.Marshal(issues)
		return raw, "", nil
	}

	getFn := func(ctx context.Context, path string) ([]byte, error) {
		switch path {
		case "pulls/11":
			return json.Marshal(map[string]any{
				"number":           11,
				"commits":          1,
				"merge_commit_sha": nil,
				"base":             map[string]any{"sha": baseSHA},
				"head":             map[string]any{"sha": badSHA},
			})
		case fmt.Sprintf("compare/%s...%s?per_page=100&page=1", baseSHA, badSHA):
			return json.Marshal(map[string]any{
				"total_commits": 1,
				"commits":       []map[string]any{{"sha": badSHA}},
			})
		case "pulls/12":
			return json.Marshal(map[string]any{
				"number":           12,
				"commits":          1,
				"merge_commit_sha": nil,
				"base":             map[string]any{"sha": baseSHA},
				"head":             map[string]any{"sha": newBadSHA},
			})
		case fmt.Sprintf("compare/%s...%s?per_page=100&page=1", baseSHA, newBadSHA):
			return json.Marshal(map[string]any{
				"total_commits": 1,
				"commits":       []map[string]any{{"sha": newBadSHA}},
			})
		default:
			return nil, fmt.Errorf("unexpected GET %s", path)
		}
	}

	// Phase 1 (cold): walks full catalog and caches PR #11's rejected commit.
	c1 := Checker{Repository: "o/r", List: listFn, Get: getFn, Cache: cache}
	if err := c1.catalog(context.Background(), map[string]bool{goodSHA: true}); err != nil {
		t.Fatalf("cold clean check failed: %v", err)
	}

	// Phase 2 (warm): uses incremental since= query and still rejects badSHA from cached PR #11.
	phase = 2
	c2 := Checker{Repository: "o/r", List: listFn, Get: getFn, Cache: cache}
	err := c2.catalog(context.Background(), map[string]bool{badSHA: true})
	if err == nil || !strings.Contains(err.Error(), "rejected PR #11") {
		t.Fatalf("expected cached rejection for PR #11, got: %v", err)
	}

	// Phase 3 (warm + new rejected PR #12): catches newBadSHA from incremental walk.
	phase = 3
	c3 := Checker{Repository: "o/r", List: listFn, Get: getFn, Cache: cache}
	err = c3.catalog(context.Background(), map[string]bool{newBadSHA: true})
	if err == nil || !strings.Contains(err.Error(), "rejected PR #12") {
		t.Fatalf("expected incremental rejection for PR #12, got: %v", err)
	}
	if len(seenPaths) != 3 {
		t.Fatalf("expected 3 list calls (1 cold + 2 incremental), got %d: %v", len(seenPaths), seenPaths)
	}
}

func TestCatalogCacheResumesAfterPartialWalkError(t *testing.T) {
	t.Parallel()
	goodSHA := strings.Repeat("e", 40)
	cache := NewCatalogCache()
	attempt := 1
	var seenPaths []string

	listFn := func(ctx context.Context, path string) ([]byte, string, error) {
		seenPaths = append(seenPaths, path)
		if attempt == 1 {
			if path == incrementalCatalogPath {
				issues := []map[string]any{
					{
						"number":                   1,
						"title":                    "Page 1 PR",
						"body":                     "clean",
						"performed_via_github_app": nil,
						"pull_request":             map[string]any{"url": "https://api.github.com/repos/o/r/pulls/1"},
						"updated_at":               "2026-12-10T09:00:00Z",
					},
				}
				raw, _ := json.Marshal(issues)
				return raw, `<https://api.github.com/repos/o/r/issues?after=cur1>; rel="next"`, nil
			}
			return nil, "", context.DeadlineExceeded
		}
		if !strings.HasPrefix(path, incrementalCatalogPath+"&since=") {
			return nil, "", fmt.Errorf("expected resumed since= query, got: %s", path)
		}
		return []byte("[]"), "", nil
	}

	c1 := Checker{Repository: "o/r", List: listFn, Cache: cache}
	if err := c1.catalog(context.Background(), map[string]bool{goodSHA: true}); err == nil {
		t.Fatalf("expected deadline error on attempt 1")
	}

	attempt = 2
	c2 := Checker{Repository: "o/r", List: listFn, Cache: cache}
	if err := c2.catalog(context.Background(), map[string]bool{goodSHA: true}); err != nil {
		t.Fatalf("expected resumed walk to succeed, got: %v", err)
	}
	if len(seenPaths) != 3 || !strings.HasPrefix(seenPaths[2], incrementalCatalogPath+"&since=") {
		t.Fatalf("expected resume via since= on attempt 2, got paths: %v", seenPaths)
	}
}

func TestCatalogCachePipelinesNextPageWhileRejectedPRInFlight(t *testing.T) {
	t.Parallel()
	baseSHA := strings.Repeat("1", 40)
	badSHA := strings.Repeat("2", 40)
	goodSHA := strings.Repeat("3", 40)
	cache := NewCatalogCache()
	page2Fetched := make(chan struct{})

	listFn := func(ctx context.Context, path string) ([]byte, string, error) {
		if path == incrementalCatalogPath {
			issues := []map[string]any{
				{
					"number":                   20,
					"title":                    "Bad PR on page 1",
					"body":                     "Co-Authored-By: Claude <noreply@anthropic.com>",
					"performed_via_github_app": nil,
					"pull_request":             map[string]any{"url": "https://api.github.com/repos/o/r/pulls/20"},
					"updated_at":               "2026-12-10T10:00:00Z",
				},
			}
			raw, _ := json.Marshal(issues)
			return raw, `<https://api.github.com/repos/o/r/issues?after=p2>; rel="next"`, nil
		}
		if strings.HasSuffix(path, "&after=p2") {
			close(page2Fetched)
			issues := []map[string]any{
				{
					"number":                   21,
					"title":                    "Clean PR on page 2",
					"body":                     "ok",
					"performed_via_github_app": nil,
					"pull_request":             map[string]any{"url": "https://api.github.com/repos/o/r/pulls/21"},
					"updated_at":               "2026-12-10T10:05:00Z",
				},
			}
			raw, _ := json.Marshal(issues)
			return raw, "", nil
		}
		return nil, "", fmt.Errorf("unexpected list path: %s", path)
	}

	getFn := func(ctx context.Context, path string) ([]byte, error) {
		switch path {
		case "pulls/20":
			// Block until page 2 is fetched — proves page fetches are not
			// serialized behind page 1's rejected-PR evidence reads.
			<-page2Fetched
			return json.Marshal(map[string]any{
				"number":           20,
				"commits":          1,
				"merge_commit_sha": nil,
				"base":             map[string]any{"sha": baseSHA},
				"head":             map[string]any{"sha": badSHA},
			})
		case fmt.Sprintf("compare/%s...%s?per_page=100&page=1", baseSHA, badSHA):
			return json.Marshal(map[string]any{
				"total_commits": 1,
				"commits":       []map[string]any{{"sha": badSHA}},
			})
		default:
			return nil, fmt.Errorf("unexpected GET %s", path)
		}
	}

	c := Checker{Repository: "o/r", List: listFn, Get: getFn, Cache: cache}
	if err := c.catalog(context.Background(), map[string]bool{goodSHA: true}); err != nil {
		t.Fatalf("pipelined catalog walk failed: %v", err)
	}
	wm, rejected := cache.snapshot("o/r")
	if wm.UTC().Format("2006-01-02T15:04:05Z") != "2026-12-10T10:05:00Z" || rejected[20] == nil {
		t.Fatalf("expected watermark=10:05:00Z and rejected[20], got wm=%v rejected=%v", wm, rejected)
	}
}

func TestCatalogCacheDoesNotCheckpointPastFailedPage(t *testing.T) {
	t.Parallel()
	goodSHA := strings.Repeat("4", 40)
	cache := NewCatalogCache()

	listFn := func(ctx context.Context, path string) ([]byte, string, error) {
		switch {
		case path == incrementalCatalogPath:
			raw, _ := json.Marshal([]map[string]any{
				{
					"number":                   30,
					"title":                    "Clean page 1",
					"body":                     "ok",
					"performed_via_github_app": nil,
					"pull_request":             map[string]any{"url": "https://api.github.com/repos/o/r/pulls/30"},
					"updated_at":               "2026-12-10T09:00:00Z",
				},
			})
			return raw, `<https://api.github.com/repos/o/r/issues?after=p2>; rel="next"`, nil
		case strings.HasSuffix(path, "&after=p2"):
			raw, _ := json.Marshal([]map[string]any{
				{
					"number":                   31,
					"title":                    "Bad page 2",
					"body":                     "Co-Authored-By: Claude <noreply@anthropic.com>",
					"performed_via_github_app": nil,
					"pull_request":             map[string]any{"url": "https://api.github.com/repos/o/r/pulls/31"},
					"updated_at":               "2026-12-10T09:30:00Z",
				},
			})
			return raw, `<https://api.github.com/repos/o/r/issues?after=p3>; rel="next"`, nil
		case strings.HasSuffix(path, "&after=p3"):
			raw, _ := json.Marshal([]map[string]any{
				{
					"number":                   32,
					"title":                    "Clean page 3",
					"body":                     "ok",
					"performed_via_github_app": nil,
					"pull_request":             map[string]any{"url": "https://api.github.com/repos/o/r/pulls/32"},
					"updated_at":               "2026-12-10T10:00:00Z",
				},
			})
			return raw, "", nil
		default:
			return nil, "", fmt.Errorf("unexpected path: %s", path)
		}
	}
	getFn := func(ctx context.Context, path string) ([]byte, error) {
		return nil, &ExecutionError{Code: "api_read", Message: "transient pull read failure"}
	}

	c := Checker{Repository: "o/r", List: listFn, Get: getFn, Cache: cache}
	if err := c.catalog(context.Background(), map[string]bool{goodSHA: true}); err == nil {
		t.Fatal("expected error from page 2 pull fetch failure")
	}
	wm, _ := cache.snapshot("o/r")
	if got := wm.UTC().Format("2006-01-02T15:04:05Z"); got != "2026-12-10T09:00:00Z" {
		t.Fatalf("watermark advanced past failed page 2: got %s, want 2026-12-10T09:00:00Z", got)
	}
}
