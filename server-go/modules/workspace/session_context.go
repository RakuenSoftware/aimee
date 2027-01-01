package workspace

import (
	"bytes"
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"regexp"
	"strings"
)

const (
	SessionContextSchemaV1      = 1
	DefaultMaxContextFiles      = 8
	DefaultMaxContextFileBytes  = 16 * 1024
	DefaultMaxContextTotalBytes = 48 * 1024
)

var defaultConventionPaths = []string{
	"AGENTS.md",
	"CLAUDE.md",
	"CONTRIBUTING.md",
	".aimee/context.md",
	"README.md",
}

// ConventionFile is one bounded workspace convention document discovered on the
// client and sent in the versioned session-start payload.
type ConventionFile struct {
	Path      string `json:"path"`
	Content   string `json:"content"`
	Truncated bool   `json:"truncated,omitempty"`
	ByteLen   int    `json:"byte_len"`
	SHA256    string `json:"sha256"`
}

// SessionContextPayload is the versioned client-to-server workspace context
// envelope sent at remote session start.
type SessionContextPayload struct {
	SchemaVersion  int              `json:"schema_version"`
	WorkspaceRoot  string           `json:"workspace_root,omitempty"`
	RemoteOnly     bool             `json:"remote_only,omitempty"`
	Files          []ConventionFile `json:"files,omitempty"`
	Truncated      bool             `json:"truncated,omitempty"`
	SkippedHostile int              `json:"skipped_hostile,omitempty"`
}

// ValidatedSessionContext is the server-validated, redacted, provenance-stamped
// workspace context ready for session prompt assembly.
type ValidatedSessionContext struct {
	SchemaVersion int              `json:"schema_version"`
	Provenance    string           `json:"provenance"` // "client_discovered" | "legacy_absent" | "remote_only"
	Files         []ConventionFile `json:"files,omitempty"`
	Truncated     bool             `json:"truncated"`
	RedactedCount int              `json:"redacted_count"`
}

// DiscoveryOptions bounds client-side workspace convention discovery.
type DiscoveryOptions struct {
	MaxFiles      int
	MaxFileBytes  int
	MaxTotalBytes int
	Candidates    []string
}

var (
	ErrUnsupportedContextSchema = errors.New("workspace: unsupported session context schema_version")
	ErrHostileContextPath       = errors.New("workspace: hostile or invalid convention path")
)

var (
	ctxPrivateKeyRE = regexp.MustCompile(`(?s)-----BEGIN [A-Z0-9 ]*PRIVATE KEY-----.*?-----END [A-Z0-9 ]*PRIVATE KEY-----`)
	ctxSecretLineRE = regexp.MustCompile(`(?im)\b(api[_-]?key|secret|password|bearer|token)\s*[:=]\s*[^\s\r\n"']+`)
	ctxTokenRE      = regexp.MustCompile(`\b(sk-[A-Za-z0-9]{10,}|ghp_[A-Za-z0-9]{10,}|AKIA[0-9A-Z]{16})\b`)
)

func normalizeRelPath(p string) (string, error) {
	cleaned := filepath.ToSlash(filepath.Clean(strings.TrimSpace(p)))
	if cleaned == "" || cleaned == "." || strings.HasPrefix(cleaned, "/") ||
		strings.HasPrefix(cleaned, "../") || strings.Contains(cleaned, "/../") || cleaned == ".." {
		return "", fmt.Errorf("%w: %q", ErrHostileContextPath, p)
	}
	return cleaned, nil
}

// DiscoverSessionContext inspects supported convention files under `root` on
// the client, refusing symlinks, path traversal, and binary/NUL files while
// enforcing strict per-file and total byte caps.
func DiscoverSessionContext(root string, opts DiscoveryOptions) (SessionContextPayload, error) {
	if opts.MaxFiles <= 0 {
		opts.MaxFiles = DefaultMaxContextFiles
	}
	if opts.MaxFileBytes <= 0 {
		opts.MaxFileBytes = DefaultMaxContextFileBytes
	}
	if opts.MaxTotalBytes <= 0 {
		opts.MaxTotalBytes = DefaultMaxContextTotalBytes
	}
	candidates := opts.Candidates
	if len(candidates) == 0 {
		candidates = defaultConventionPaths
	}

	payload := SessionContextPayload{
		SchemaVersion: SessionContextSchemaV1,
		WorkspaceRoot: root,
	}

	if strings.TrimSpace(root) == "" {
		payload.RemoteOnly = true
		return payload, nil
	}
	info, err := os.Stat(root)
	if err != nil || !info.IsDir() {
		// Absent repository or directory is handled cleanly as empty context.
		return payload, nil
	}

	totalBytes := 0
	for _, rel := range candidates {
		if len(payload.Files) >= opts.MaxFiles {
			payload.Truncated = true
			break
		}
		cleanRel, err := normalizeRelPath(rel)
		if err != nil {
			payload.SkippedHostile++
			continue
		}
		full := filepath.Join(root, filepath.FromSlash(cleanRel))
		// Refuse any symlink anywhere in the path relative to root.
		if isSymlinkedComponent(root, cleanRel) {
			payload.SkippedHostile++
			continue
		}
		fi, err := os.Lstat(full)
		if err != nil {
			continue // absent convention file is normal
		}
		if !fi.Mode().IsRegular() {
			payload.SkippedHostile++
			continue
		}
		raw, err := os.ReadFile(full)
		if err != nil {
			continue
		}
		// Reject binary/NUL payloads as hostile.
		if bytes.IndexByte(raw, 0) >= 0 {
			payload.SkippedHostile++
			continue
		}

		truncated := false
		if len(raw) > opts.MaxFileBytes {
			raw = raw[:opts.MaxFileBytes]
			truncated = true
		}
		remaining := opts.MaxTotalBytes - totalBytes
		if remaining <= 0 {
			payload.Truncated = true
			break
		}
		if len(raw) > remaining {
			raw = raw[:remaining]
			truncated = true
			payload.Truncated = true
		}
		sum := sha256.Sum256(raw)
		payload.Files = append(payload.Files, ConventionFile{
			Path:      cleanRel,
			Content:   string(raw),
			Truncated: truncated,
			ByteLen:   len(raw),
			SHA256:    hex.EncodeToString(sum[:]),
		})
		totalBytes += len(raw)
		if truncated {
			payload.Truncated = true
		}
	}
	return payload, nil
}

func isSymlinkedComponent(root, relSlash string) bool {
	parts := strings.Split(relSlash, "/")
	cur := root
	for _, part := range parts {
		cur = filepath.Join(cur, part)
		fi, err := os.Lstat(cur)
		if err != nil {
			return false
		}
		if fi.Mode()&os.ModeSymlink != 0 {
			return true
		}
	}
	return false
}

// ValidateAndSanitizeSessionContext enforces server-side schema validation,
// path safety, truncation caps, secret redaction, and provenance stamping.
// Old clients omitting schema_version (0) degrade gracefully as `legacy_absent`.
func ValidateAndSanitizeSessionContext(in *SessionContextPayload) (ValidatedSessionContext, error) {
	if in == nil || in.SchemaVersion == 0 {
		return ValidatedSessionContext{
			SchemaVersion: 0,
			Provenance:    "legacy_absent",
		}, nil
	}
	if in.SchemaVersion != SessionContextSchemaV1 {
		return ValidatedSessionContext{}, fmt.Errorf("%w: %d", ErrUnsupportedContextSchema, in.SchemaVersion)
	}
	if in.RemoteOnly {
		return ValidatedSessionContext{
			SchemaVersion: SessionContextSchemaV1,
			Provenance:    "remote_only",
		}, nil
	}

	out := ValidatedSessionContext{
		SchemaVersion: SessionContextSchemaV1,
		Provenance:    "client_discovered",
		Truncated:     in.Truncated,
	}

	total := 0
	for _, f := range in.Files {
		if len(out.Files) >= DefaultMaxContextFiles {
			out.Truncated = true
			break
		}
		cleanRel, err := normalizeRelPath(f.Path)
		if err != nil {
			return ValidatedSessionContext{}, err
		}
		if strings.IndexByte(f.Content, 0) >= 0 {
			return ValidatedSessionContext{}, fmt.Errorf("%w: binary content in %s", ErrHostileContextPath, cleanRel)
		}

		content, redactions := redactContextSecrets(f.Content)
		out.RedactedCount += redactions

		trunc := f.Truncated
		if len(content) > DefaultMaxContextFileBytes {
			content = content[:DefaultMaxContextFileBytes]
			trunc = true
		}
		rem := DefaultMaxContextTotalBytes - total
		if rem <= 0 {
			out.Truncated = true
			break
		}
		if len(content) > rem {
			content = content[:rem]
			trunc = true
			out.Truncated = true
		}
		sum := sha256.Sum256([]byte(content))
		out.Files = append(out.Files, ConventionFile{
			Path:      cleanRel,
			Content:   content,
			Truncated: trunc,
			ByteLen:   len(content),
			SHA256:    hex.EncodeToString(sum[:]),
		})
		total += len(content)
		if trunc {
			out.Truncated = true
		}
	}
	return out, nil
}

func redactContextSecrets(in string) (string, int) {
	count := 0
	out := ctxPrivateKeyRE.ReplaceAllStringFunc(in, func(_ string) string {
		count++
		return "[REDACTED_PRIVATE_KEY]"
	})
	out = ctxTokenRE.ReplaceAllStringFunc(out, func(_ string) string {
		count++
		return "[REDACTED_TOKEN]"
	})
	out = ctxSecretLineRE.ReplaceAllStringFunc(out, func(m string) string {
		if strings.Contains(m, "[REDACTED") {
			return m
		}
		count++
		idx := strings.IndexAny(m, ":=")
		if idx < 0 {
			return "[REDACTED]"
		}
		return m[:idx+1] + " [REDACTED]"
	})
	return out, count
}
