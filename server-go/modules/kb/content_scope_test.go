package kb

import "testing"

func TestContentScopeVisibilityProjectYouCannotSeeReturnsNothing(t *testing.T) {
	alice := ReadPrincipal{
		UserID:            "alice",
		TenantID:          "org-1",
		VisibleProjects:   map[string]struct{}{"proj-a": {}},
		VisibleWorkspaces: map[string]struct{}{"ws-a": {}},
		AllowGlobal:       true,
	}

	records := []ScopedRecord{
		{ID: "r-proj-a", TenantID: "org-1", ScopeKind: ScopeProject, ScopeValue: "proj-a"},
		{ID: "r-proj-b", TenantID: "org-1", ScopeKind: ScopeProject, ScopeValue: "proj-b"}, // invisible project
		{ID: "r-other-tenant", TenantID: "org-2", ScopeKind: ScopeProject, ScopeValue: "proj-a"},
		{ID: "r-ws-a", TenantID: "org-1", ScopeKind: ScopeWorkspace, ScopeValue: "ws-a"},
		{ID: "r-ws-b", TenantID: "org-1", ScopeKind: ScopeWorkspace, ScopeValue: "ws-b"},
		{ID: "r-global", TenantID: "org-1", ScopeKind: ScopeGlobal, ScopeValue: "_global"},
		{ID: "r-alice-personal", TenantID: "org-1", ScopeKind: ScopePersonal, OwnerUser: "alice"},
		{ID: "r-bob-personal", TenantID: "org-1", ScopeKind: ScopePersonal, OwnerUser: "bob"},
		{ID: "r-unknown", TenantID: "org-1", ScopeKind: "invalid", ScopeValue: "proj-a"},
	}

	got := FilterVisibleRecords(alice, records)
	wantIDs := map[string]bool{"r-proj-a": true, "r-ws-a": true, "r-global": true, "r-alice-personal": true}
	if len(got) != len(wantIDs) {
		t.Fatalf("expected %d visible records, got %d: %+v", len(wantIDs), len(got), got)
	}
	for _, rec := range got {
		if !wantIDs[rec.ID] {
			t.Fatalf("leaked unauthorized record %+v", rec)
		}
	}

	// Unauthenticated principal sees nothing (even global).
	if n := len(FilterVisibleRecords(ReadPrincipal{}, records)); n != 0 {
		t.Fatalf("unauthenticated principal must see 0 records, got %d", n)
	}
}
