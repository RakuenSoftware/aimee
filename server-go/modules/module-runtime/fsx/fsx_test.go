package fsx

import (
	"os"
	"path/filepath"
	"testing"
)

func TestWriteFileAtomic(t *testing.T) {
	dir := t.TempDir()
	target := filepath.Join(dir, "state.json")

	if err := WriteFileAtomic(target, []byte("first"), 0o600, ".state-*.tmp", true); err != nil {
		t.Fatalf("first write: %v", err)
	}
	got, err := os.ReadFile(target)
	if err != nil || string(got) != "first" {
		t.Fatalf("read after first write = %q, %v", got, err)
	}

	if err := WriteFileAtomic(target, []byte("second"), 0o600, "", false); err != nil {
		t.Fatalf("overwrite: %v", err)
	}
	got, err = os.ReadFile(target)
	if err != nil || string(got) != "second" {
		t.Fatalf("read after overwrite = %q, %v", got, err)
	}
}
