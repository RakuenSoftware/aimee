package audit

import (
	"encoding/json"
	"errors"
	"net/http"
	"net/http/httptest"
	"testing"
	"time"
)

type stubActivitySource struct {
	name string
	recs []ActivityRecord
	err  error
}

func (s stubActivitySource) Name() string { return s.name }
func (s stubActivitySource) ListActivity(_, _ time.Time) ([]ActivityRecord, error) {
	if s.err != nil {
		return nil, s.err
	}
	return s.recs, nil
}

func TestActivityUnifiedPaginationGroupingAndRetention(t *testing.T) {
	now := time.Date(2027, 1, 1, 12, 0, 0, 0, time.UTC)
	actions := stubActivitySource{
		name: "worm-actions",
		recs: []ActivityRecord{
			{ID: "a1", Sequence: 10, Timestamp: now.Add(-1 * time.Hour), Source: "worm-actions", Kind: ActivityKindAction, TenantID: "t1", Actor: "alice", Action: "git.push", Verdict: "allow", PolicyRev: "rev-4", ProvenanceRef: "worm:10", CorrelationID: "corr-1"},
			{ID: "a2", Sequence: 9, Timestamp: now.Add(-1 * time.Hour), Source: "worm-actions", Kind: ActivityKindAction, TenantID: "t1", Actor: "alice", Action: "tool.call", Verdict: "deny", PolicyRev: "rev-4", ProvenanceRef: "worm:9", CorrelationID: "corr-1"},
			{ID: "expired", Sequence: 1, Timestamp: now.AddDate(0, 0, -120), Source: "worm-actions", Kind: ActivityKindAction, TenantID: "t1", Actor: "alice", Action: "old", Verdict: "allow"},
		},
	}
	ops := stubActivitySource{
		name: "kb-operational",
		recs: []ActivityRecord{
			{ID: "o1", Sequence: 50, Timestamp: now.Add(-30 * time.Minute), Source: "kb-operational", Kind: ActivityKindOperational, TenantID: "t1", Actor: "alice", Action: "grant.mint", Verdict: "allow", ProvenanceRef: "kb:50", CorrelationID: "corr-2"},
			{ID: "o2", Sequence: 49, Timestamp: now.Add(-2 * time.Hour), Source: "kb-operational", Kind: ActivityKindOperational, TenantID: "t2", Actor: "bob", Action: "grant.mint", Verdict: "allow", ProvenanceRef: "kb:49", CorrelationID: "corr-bob"},
		},
	}

	svc := NewActivityService(30, actions, ops)
	svc.now = func() time.Time { return now }

	admin := CallerPrincipal{Actor: "ops-admin", TenantID: "t1", IsAdmin: true}

	// Page 1 (limit 2) returns o1, a1 in deterministic descending order; expired clipped by 30d retention.
	p1, err := svc.Query(admin, ActivityQuery{TenantID: "t1", Limit: 2, GroupBy: "correlation"})
	if err != nil {
		t.Fatalf("page 1 error: %v", err)
	}
	if !p1.Complete || len(p1.Items) != 2 || p1.NextCursor == "" {
		t.Fatalf("unexpected page 1: complete=%v len=%d cursor=%q", p1.Complete, len(p1.Items), p1.NextCursor)
	}
	if p1.Items[0].ID != "o1" || p1.Items[1].ID != "a1" {
		t.Fatalf("unexpected page 1 ordering: %+v", p1.Items)
	}
	if len(p1.Groups) != 2 || p1.Items[0].ProvenanceRef != "kb:50" || p1.Items[1].ProvenanceRef != "worm:10" {
		t.Fatalf("grouping/provenance mismatch: %+v", p1)
	}

	// Page 2 resumes cleanly after cursor with no duplicates or skipped entries.
	p2, err := svc.Query(admin, ActivityQuery{TenantID: "t1", Limit: 2, Cursor: p1.NextCursor})
	if err != nil {
		t.Fatalf("page 2 error: %v", err)
	}
	if len(p2.Items) != 1 || p2.Items[0].ID != "a2" || p2.NextCursor != "" {
		t.Fatalf("unexpected page 2: %+v", p2)
	}

	// Malformed cursor fails closed.
	if _, err := svc.Query(admin, ActivityQuery{Cursor: "!!!not-base64"}); !errors.Is(err, ErrInvalidCursor) {
		t.Fatalf("expected ErrInvalidCursor, got %v", err)
	}
}

func TestActivityAuthorizationAndDegradedSourceHonesty(t *testing.T) {
	now := time.Date(2027, 1, 1, 12, 0, 0, 0, time.UTC)
	healthy := stubActivitySource{
		name: "worm-actions",
		recs: []ActivityRecord{
			{ID: "a1", Sequence: 1, Timestamp: now.Add(-5 * time.Minute), Kind: ActivityKindAction, TenantID: "t1", Actor: "alice", Action: "read", Verdict: "allow"},
			{ID: "b1", Sequence: 2, Timestamp: now.Add(-4 * time.Minute), Kind: ActivityKindAction, TenantID: "t2", Actor: "bob", Action: "write", Verdict: "allow"},
		},
	}
	broken := stubActivitySource{
		name: "kb-operational",
		err:  errors.New("kb unreachable: dial timeout"),
	}
	svc := NewActivityService(90, healthy, broken)
	svc.now = func() time.Time { return now }

	alice := CallerPrincipal{Actor: "alice", TenantID: "t1", IsAdmin: false}

	// Cross-tenant query is forbidden.
	if _, err := svc.Query(alice, ActivityQuery{TenantID: "t2"}); !errors.Is(err, ErrForbiddenScope) {
		t.Fatalf("expected ErrForbiddenScope for cross-tenant query, got %v", err)
	}
	// Cross-actor query is forbidden for non-admin.
	if _, err := svc.Query(alice, ActivityQuery{Actor: "bob"}); !errors.Is(err, ErrForbiddenScope) {
		t.Fatalf("expected ErrForbiddenScope for cross-actor query, got %v", err)
	}

	// Scoped query succeeds, isolates alice/t1, and explicitly marks complete=false due to broken source.
	res, err := svc.Query(alice, ActivityQuery{})
	if err != nil {
		t.Fatalf("alice query failed: %v", err)
	}
	if res.Complete {
		t.Fatalf("degraded source must set complete=false")
	}
	if len(res.DegradedSources) != 1 || res.DegradedSources[0] != "kb-operational" {
		t.Fatalf("expected degraded_sources=[kb-operational], got %+v", res.DegradedSources)
	}
	if len(res.Items) != 1 || res.Items[0].ID != "a1" {
		t.Fatalf("expected only alice/t1 item, got %+v", res.Items)
	}

	// Exercise HTTP handler for /v1/audit/activity.
	h := svc.HTTPHandler(func(_ *http.Request) CallerPrincipal { return alice })
	req := httptest.NewRequest(http.MethodGet, "/v1/audit/activity?limit=10", nil)
	rec := httptest.NewRecorder()
	h.ServeHTTP(rec, req)
	if rec.Code != http.StatusOK {
		t.Fatalf("expected 200, got %d: %s", rec.Code, rec.Body.String())
	}
	var decoded ActivityResponse
	if err := json.Unmarshal(rec.Body.Bytes(), &decoded); err != nil {
		t.Fatalf("invalid json: %v", err)
	}
	if decoded.Complete || len(decoded.Items) != 1 {
		t.Fatalf("unexpected HTTP envelope: %+v", decoded)
	}

	// HTTP forbidden cross-tenant returns 403.
	req403 := httptest.NewRequest(http.MethodGet, "/v1/audit/activity?tenant=t2", nil)
	rec403 := httptest.NewRecorder()
	h.ServeHTTP(rec403, req403)
	if rec403.Code != http.StatusForbidden {
		t.Fatalf("expected 403 for cross-tenant HTTP query, got %d", rec403.Code)
	}
}
