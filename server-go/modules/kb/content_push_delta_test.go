package kb

import (
	"errors"
	"testing"
)

func TestContentPushDeltaIdentityWatermarksTombstonesAndAuthz(t *testing.T) {
	// R1: Same repo across HTTPS vs SSH normalizes to one project; forks are distinct.
	pA := ResolveProjectIdentity("", "https://github.com/Org/Repo.git", "", "/home/a/repo", "tree1")
	pB := ResolveProjectIdentity("", "git@github.com:org/repo.git", "", "/home/b/repo", "tree1")
	pFork := ResolveProjectIdentity("", "https://github.com/ForkUser/Repo.git", "", "/home/c/repo", "tree1")
	if pA != pB {
		t.Fatalf("same repo checkouts must deduplicate: %q vs %q", pA, pB)
	}
	if pA == pFork {
		t.Fatalf("forks must stay distinct projects: %q", pA)
	}

	store := NewContentPushDeltaStore()
	store.AuthorizeProjectOwner(pA, "tenant-1")

	// R6: Unauthorized tenant push returns 403 error.
	if _, err := store.ApplyDelta(ContentPushDelta{TenantID: "tenant-2", ProjectID: pA, Generation: 1}); !errors.Is(err, ErrPushUnauthorizedTenant) {
		t.Fatalf("expected ErrPushUnauthorizedTenant, got %v", err)
	}

	// Initial push embeds 2 chunks.
	r1, err := store.ApplyDelta(ContentPushDelta{
		TenantID: "tenant-1", ProjectID: pA, Generation: 2,
		Items: []ContentPushItem{{Path: "main.go", Version: 2, ContentHash: "h2", ChunkHashes: []string{"c1", "c2"}}},
	})
	if err != nil || r1.ReembeddedChunks != 2 {
		t.Fatalf("initial push failed: %+v err=%v", r1, err)
	}

	// Same-version retry re-embeds ZERO chunks.
	rRetry, err := store.ApplyDelta(ContentPushDelta{
		TenantID: "tenant-1", ProjectID: pA, Generation: 2,
		Items: []ContentPushItem{{Path: "main.go", Version: 2, ContentHash: "h2", ChunkHashes: []string{"c1", "c2"}}},
	})
	if err != nil || rRetry.ReembeddedChunks != 0 || rRetry.ReusedChunks != 2 {
		t.Fatalf("retry must re-embed 0 chunks: %+v err=%v", rRetry, err)
	}

	// Out-of-order older item delta is a no-op (per-item watermark rejects it).
	rStale, err := store.ApplyDelta(ContentPushDelta{
		TenantID: "tenant-1", ProjectID: pA, Generation: 2,
		Items: []ContentPushItem{{Path: "main.go", Version: 1, ContentHash: "h1", ChunkHashes: []string{"old"}}},
	})
	if err != nil || rStale.SkippedStale != 1 || rStale.AppliedItems != 0 {
		t.Fatalf("stale item should be skipped: %+v err=%v", rStale, err)
	}

	// Delete writes tombstone; stale replay cannot resurrect; higher version cleanly replaces.
	if _, err := store.ApplyDelta(ContentPushDelta{
		TenantID: "tenant-1", ProjectID: pA, Generation: 3,
		Items: []ContentPushItem{{Path: "main.go", Version: 3, Deleted: true}},
	}); err != nil {
		t.Fatal(err)
	}
	rResurrect, err := store.ApplyDelta(ContentPushDelta{
		TenantID: "tenant-1", ProjectID: pA, Generation: 3,
		Items: []ContentPushItem{{Path: "main.go", Version: 3, ContentHash: "h3", ChunkHashes: []string{"c3"}}},
	})
	if err != nil || rResurrect.SkippedStale != 1 {
		t.Fatalf("stale replay after tombstone must not resurrect: %+v err=%v", rResurrect, err)
	}
	paths, _ := store.ActivePaths("tenant-1", pA)
	if len(paths) != 0 {
		t.Fatalf("tombstoned file resurrected: %v", paths)
	}

	// Re-add at version 4 succeeds cleanly.
	rReadd, err := store.ApplyDelta(ContentPushDelta{
		TenantID: "tenant-1", ProjectID: pA, Generation: 4,
		Items: []ContentPushItem{{Path: "main.go", Version: 4, ContentHash: "h4", ChunkHashes: []string{"c4"}}},
	})
	if err != nil || rReadd.AppliedItems != 1 || rReadd.ReembeddedChunks != 1 {
		t.Fatalf("higher-version re-add failed: %+v err=%v", rReadd, err)
	}
}
