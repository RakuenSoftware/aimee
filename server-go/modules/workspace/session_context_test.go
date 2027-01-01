package workspace

import (
	"errors"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func TestSessionContextDiscoveryAbsentHostileLargeAndRemoteOnly(t *testing.T) {
	// 1. Remote-only (empty root).
	ro, err := DiscoverSessionContext("", DiscoveryOptions{})
	if err != nil || !ro.RemoteOnly || ro.SchemaVersion != SessionContextSchemaV1 {
		t.Fatalf("unexpected remote-only payload: %+v err=%v", ro, err)
	}
	valRO, err := ValidateAndSanitizeSessionContext(&ro)
	if err != nil || valRO.Provenance != "remote_only" {
		t.Fatalf("unexpected validated remote-only: %+v err=%v", valRO, err)
	}

	// 2. Absent repository directory degrades cleanly.
	absent, err := DiscoverSessionContext(filepath.Join(t.TempDir(), "missing-repo"), DiscoveryOptions{})
	if err != nil || len(absent.Files) != 0 {
		t.Fatalf("expected empty context for missing dir, got %+v err=%v", absent, err)
	}

	// 3. Old client (nil or schema_version=0) degrades gracefully.
	legacy, err := ValidateAndSanitizeSessionContext(nil)
	if err != nil || legacy.Provenance != "legacy_absent" {
		t.Fatalf("unexpected legacy validation: %+v err=%v", legacy, err)
	}

	// 4. Hostile files (symlink, binary NUL) skipped; oversized file truncated; secrets redacted.
	root := t.TempDir()
	secretTarget := filepath.Join(t.TempDir(), "outside.txt")
	_ = os.WriteFile(secretTarget, []byte("outside-secret"), 0o600)

	_ = os.WriteFile(filepath.Join(root, "AGENTS.md"), []byte("Rule 1: test\napi_key=supersecretvalue123\nsk-abcdef1234567890\n"), 0o600)
	_ = os.Symlink(secretTarget, filepath.Join(root, "CLAUDE.md"))
	_ = os.WriteFile(filepath.Join(root, "CONTRIBUTING.md"), []byte("bad\x00binary"), 0o600)
	_ = os.WriteFile(filepath.Join(root, "README.md"), []byte(strings.Repeat("A", 30000)), 0o600)

	disc, err := DiscoverSessionContext(root, DiscoveryOptions{MaxFileBytes: 4096, MaxTotalBytes: 6000})
	if err != nil {
		t.Fatalf("discover failed: %v", err)
	}
	if disc.SkippedHostile != 2 {
		t.Fatalf("expected 2 hostile files skipped (symlink + binary), got %d", disc.SkippedHostile)
	}
	if !disc.Truncated || len(disc.Files) != 2 {
		t.Fatalf("expected 2 valid files with truncation, got len=%d trunc=%v", len(disc.Files), disc.Truncated)
	}

	validated, err := ValidateAndSanitizeSessionContext(&disc)
	if err != nil {
		t.Fatalf("server validation failed: %v", err)
	}
	if validated.Provenance != "client_discovered" || validated.RedactedCount < 2 {
		t.Fatalf("expected client_discovered with >=2 redactions, got %+v", validated)
	}
	if strings.Contains(validated.Files[0].Content, "supersecretvalue123") ||
		strings.Contains(validated.Files[0].Content, "sk-abcdef1234567890") {
		t.Fatalf("secrets leaked after sanitization: %s", validated.Files[0].Content)
	}
}

func TestSessionContextServerRejectsTraversalAndBadSchema(t *testing.T) {
	_, err := ValidateAndSanitizeSessionContext(&SessionContextPayload{
		SchemaVersion: 99,
	})
	if !errors.Is(err, ErrUnsupportedContextSchema) {
		t.Fatalf("expected ErrUnsupportedContextSchema, got %v", err)
	}

	_, err = ValidateAndSanitizeSessionContext(&SessionContextPayload{
		SchemaVersion: SessionContextSchemaV1,
		Files:         []ConventionFile{{Path: "../../etc/passwd", Content: "root:x:0:0"}},
	})
	if !errors.Is(err, ErrHostileContextPath) {
		t.Fatalf("expected ErrHostileContextPath, got %v", err)
	}
}
