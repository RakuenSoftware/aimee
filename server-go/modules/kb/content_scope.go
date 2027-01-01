package kb

import (
	"strings"
)

// ContentScopeKind enumerates the authoritative read-visibility scopes across
// KB content, code index, workspace, and memory.
type ContentScopeKind string

const (
	ScopeGlobal    ContentScopeKind = "global"
	ScopeWorkspace ContentScopeKind = "workspace"
	ScopeProject   ContentScopeKind = "project"
	ScopePersonal  ContentScopeKind = "personal"
)

// ReadPrincipal carries the authenticated user's exact project, workspace, and
// tenant memberships resolved by the Go authorization owner.
type ReadPrincipal struct {
	UserID            string
	TenantID          string
	VisibleProjects   map[string]struct{}
	VisibleWorkspaces map[string]struct{}
	AllowGlobal       bool
}

// ScopedRecord represents one candidate KB/code/workspace/memory item.
type ScopedRecord struct {
	ID         string
	TenantID   string
	ScopeKind  ContentScopeKind
	ScopeValue string
	OwnerUser  string
}

// AuthorizeContentRead implements the fail-closed invariant:
// "a project you cannot see returns nothing". Unknown or empty scopes fail closed.
func AuthorizeContentRead(p ReadPrincipal, rec ScopedRecord) bool {
	if strings.TrimSpace(p.UserID) == "" || strings.TrimSpace(p.TenantID) == "" {
		return false
	}
	if rec.TenantID != "" && rec.TenantID != p.TenantID {
		return false
	}
	switch rec.ScopeKind {
	case ScopeGlobal:
		return p.AllowGlobal && rec.ScopeValue == "_global"
	case ScopeWorkspace:
		if rec.ScopeValue == "_shared" {
			return p.AllowGlobal
		}
		_, ok := p.VisibleWorkspaces[rec.ScopeValue]
		return ok
	case ScopeProject:
		if strings.TrimSpace(rec.ScopeValue) == "" {
			return false
		}
		_, ok := p.VisibleProjects[rec.ScopeValue]
		return ok
	case ScopePersonal:
		return rec.OwnerUser != "" && rec.OwnerUser == p.UserID
	default:
		return false
	}
}

// FilterVisibleRecords returns only records authorized for `p`. Records from
// invisible projects are omitted without leaking existence.
func FilterVisibleRecords(p ReadPrincipal, candidates []ScopedRecord) []ScopedRecord {
	out := make([]ScopedRecord, 0, len(candidates))
	for _, rec := range candidates {
		if AuthorizeContentRead(p, rec) {
			out = append(out, rec)
		}
	}
	return out
}
