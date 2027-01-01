package workspace

import (
	"errors"
	"os"
	"path/filepath"
	"testing"
)

func TestTurnRewindRestoresAndRefusesExternalEditConflicts(t *testing.T) {
	ws := t.TempDir()
	existing := filepath.Join(ws, "app.go")
	created := filepath.Join(ws, "new.go")
	if err := os.WriteFile(existing, []byte("v1\n"), 0o644); err != nil {
		t.Fatal(err)
	}

	cs, err := CapturePreTurn("turn-1", "sess-1", ws, []string{"app.go", "new.go"})
	if err != nil {
		t.Fatal(err)
	}
	// Simulate turn edits.
	_ = os.WriteFile(existing, []byte("v2-by-turn\n"), 0o644)
	_ = os.WriteFile(created, []byte("created-by-turn\n"), 0o644)
	if err := cs.SealPostTurn(); err != nil {
		t.Fatal(err)
	}

	// Simulate an external conflicting edit -> Rewind must fail closed without touching either file.
	_ = os.WriteFile(existing, []byte("v3-external-human-edit\n"), 0o644)
	if _, err := cs.Rewind(); !errors.Is(err, ErrRewindConflictExternalEdit) {
		t.Fatalf("expected ErrRewindConflictExternalEdit, got %v", err)
	}
	if _, err := os.Stat(created); err != nil {
		t.Fatal("failed rewind must not partially delete new.go")
	}

	// Restore to sealed post-turn state -> Rewind succeeds cleanly.
	_ = os.WriteFile(existing, []byte("v2-by-turn\n"), 0o644)
	rec, err := cs.Rewind()
	if err != nil || rec.RestoredFiles != 1 || rec.DeletedFiles != 1 {
		t.Fatalf("rewind failed: %+v err=%v", rec, err)
	}
	b, _ := os.ReadFile(existing)
	if string(b) != "v1\n" {
		t.Fatalf("expected app.go restored to v1, got %q", string(b))
	}
	if _, err := os.Stat(created); !errors.Is(err, os.ErrNotExist) {
		t.Fatal("expected new.go deleted on rewind")
	}
	// Double rewind refused.
	if _, err := cs.Rewind(); !errors.Is(err, ErrRewindAlreadyApplied) {
		t.Fatalf("expected ErrRewindAlreadyApplied, got %v", err)
	}
}
