package families

import (
	"context"
	"fmt"
	"testing"
	"time"

	store "github.com/RakuenSoftware/aimee/server-go/modules/aimee"
)

// Exercises sessionStateSave and sessionStateLoad against real PostgreSQL with
// all six child collections populated (including unsigned 64-bit file hashes
// above 2^63-1) and verifies every statement uses only store-wire-safe types.
func TestGuardrailStateSaveLoadRoundTripLive(t *testing.T) {
	t.Parallel()
	pool := livePool(t)
	ctx := context.Background()
	tx, err := pool.Begin(ctx)
	if err != nil {
		t.Fatal(err)
	}
	defer func() { _ = tx.Rollback(ctx) }()
	schema := fmt.Sprintf("guardrail_state_live_%d", time.Now().UnixNano())
	if _, err = tx.Exec(ctx, "CREATE SCHEMA "+schema); err != nil {
		t.Fatal(err)
	}
	if _, err = tx.Exec(ctx, "SET LOCAL search_path="+schema); err != nil {
		t.Fatal(err)
	}
	migrations, err := Migrations()
	if err != nil {
		t.Fatal(err)
	}
	for _, m := range migrations {
		if m.Name == "schema_guardrail.sql" {
			for _, statement := range m.Statements {
				if _, err := tx.Exec(ctx, statement); err != nil {
					t.Fatal(err)
				}
			}
			break
		}
	}

	q := cacheReplayQueryer{traceReplayQueryer{tx}}

	f := saveFrame("live-sess-1")
	f[offSessionMode] = "review"
	f[offGuardrailMode] = "auto"
	f[offTDDMode] = "on"
	f[offActiveTaskID] = "99"
	f[offHookCalls] = "12"
	f[offSeenCount] = "2"
	f[offSeenPaths] = "/a.go"
	f[offSeenPaths+1] = "/b.go"
	f[offReadPathCnt] = "1"
	f[offReadPaths] = "/r.go"
	f[offWorktreeCnt] = "1"
	f[offWorktrees] = "/repo"
	f[offWorktrees+1] = "/repo/.wt"
	f[offTDDWriteCnt] = "2"
	f[offTDDWrites] = "foo"
	f[offTDDWrites+1] = "1"
	f[offTDDWrites+2] = "bar"
	f[offTDDWrites+3] = "0"
	f[offAPHitCnt] = "1"
	f[offAPHits] = "7"
	f[offAPHits+1] = "3"
	f[offFileHashCnt] = "1"
	f[offFileHashes] = "/f.go"
	f[offFileHashes+1] = "18446744073709551615"

	status, _, err := sessionStateSave(ctx, q, f)
	if err != nil || status != store.StatusOK {
		t.Fatalf("save: status=%d err=%v", status, err)
	}

	status, cells, err := sessionStateLoad(ctx, q, []string{"live-sess-1"})
	if err != nil || status != store.StatusOK {
		t.Fatalf("load: status=%d err=%v", status, err)
	}
	if len(cells) != loadFields {
		t.Fatalf("load width = %d, want %d", len(cells), loadFields)
	}
	if cells[offSessionMode-1] != "review" || cells[offHookCalls-1] != "12" {
		t.Fatalf("scalars = %q %q", cells[offSessionMode-1], cells[offHookCalls-1])
	}
	if cells[offSeenCount-1] != "2" || cells[offSeenPaths-1] != "/a.go" || cells[offSeenPaths] != "/b.go" {
		t.Fatalf("seen = %q %q %q", cells[offSeenCount-1], cells[offSeenPaths-1], cells[offSeenPaths])
	}
	if cells[offReadPathCnt-1] != "1" || cells[offReadPaths-1] != "/r.go" {
		t.Fatalf("read = %q %q", cells[offReadPathCnt-1], cells[offReadPaths-1])
	}
	if cells[offWorktreeCnt-1] != "1" || cells[offWorktrees-1] != "/repo" || cells[offWorktrees] != "/repo/.wt" {
		t.Fatalf("wt = %q %q %q", cells[offWorktreeCnt-1], cells[offWorktrees-1], cells[offWorktrees])
	}
	if cells[offTDDWriteCnt-1] != "2" || cells[offTDDWrites-1] != "foo" || cells[offTDDWrites] != "1" ||
		cells[offTDDWrites+1] != "bar" || cells[offTDDWrites+2] != "0" {
		t.Fatalf("tdd = %v", cells[offTDDWrites-1:offTDDWrites+3])
	}
	if cells[offAPHitCnt-1] != "1" || cells[offAPHits-1] != "7" || cells[offAPHits] != "3" {
		t.Fatalf("ap = %q %q %q", cells[offAPHitCnt-1], cells[offAPHits-1], cells[offAPHits])
	}
	if cells[offFileHashCnt-1] != "1" || cells[offFileHashes-1] != "/f.go" || cells[offFileHashes] != "18446744073709551615" {
		t.Fatalf("fh = %q %q %q", cells[offFileHashCnt-1], cells[offFileHashes-1], cells[offFileHashes])
	}

	// Re-saving empty collections must clear all children cleanly.
	empty := saveFrame("live-sess-1")
	status, _, err = sessionStateSave(ctx, q, empty)
	if err != nil || status != store.StatusOK {
		t.Fatalf("empty save: status=%d err=%v", status, err)
	}
	status, cells, err = sessionStateLoad(ctx, q, []string{"live-sess-1"})
	if err != nil || status != store.StatusOK {
		t.Fatalf("empty load: status=%d err=%v", status, err)
	}
	for _, at := range []int{offSeenCount, offReadPathCnt, offWorktreeCnt, offTDDWriteCnt, offAPHitCnt, offFileHashCnt} {
		if cells[at-1] != "0" {
			t.Fatalf("count at %d = %q, want 0", at, cells[at-1])
		}
	}
}
