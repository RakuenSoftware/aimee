package governance

import (
	"crypto/ed25519"
	"crypto/rand"
	"errors"
	"testing"
)

type memSubjectStore struct {
	name    string
	rows    map[string]int
	fail    error
	leakOne bool
}

func (m *memSubjectStore) StoreName() string { return m.name }
func (m *memSubjectStore) CountSubjectRows(subj string) (int, error) {
	if m.fail != nil {
		return 0, m.fail
	}
	return m.rows[subj], nil
}
func (m *memSubjectStore) EraseSubjectRows(subj string) (int, error) {
	if m.fail != nil {
		return 0, m.fail
	}
	n := m.rows[subj]
	if m.leakOne && n > 0 {
		m.rows[subj] = 1
		return n - 1, nil
	}
	m.rows[subj] = 0
	return n, nil
}

func TestPrivacyDSRPlanEraseSignedReceiptCoverageLatchAndResidualCheck(t *testing.T) {
	pub, priv, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	tombs := NewErasureTombstoneStore()
	s1 := &memSubjectStore{name: "memories", rows: map[string]int{"alice": 4, "bob": 2}}
	s2 := &memSubjectStore{name: "documents", rows: map[string]int{"alice": 3}}
	svc := NewPrivacyDSRService(tombs, priv, s1, s2)

	// Unauthorized third party refused.
	if _, err := svc.Execute(DSRRequest{RequestID: "r0", SubjectID: "alice", RequesterID: "bob", Action: "erase"}); !errors.Is(err, ErrDSRUnauthorized) {
		t.Fatalf("expected ErrDSRUnauthorized, got %v", err)
	}

	// Dry-run reports matched rows without erasing.
	plan, err := svc.Execute(DSRRequest{RequestID: "r1", SubjectID: "alice", RequesterID: "alice", Action: "dry_run"})
	if err != nil || !plan.CoverageAllOK || plan.StoreOutcomes[0].MatchedRows != 4 || s1.rows["alice"] != 4 {
		t.Fatalf("dry_run failed: %+v err=%v", plan, err)
	}

	// Self-requested erasure clears all stores, writes durable tombstone, verifies zero residual, and signs receipt.
	rec, err := svc.Execute(DSRRequest{RequestID: "r2", SubjectID: "alice", RequesterID: "alice", Action: "erase", Reason: "art-17"})
	if err != nil || !rec.CoverageAllOK || !rec.ResidualZero {
		t.Fatalf("erase failed: %+v err=%v", rec, err)
	}
	if !VerifyDSRReceipt(rec, pub) {
		t.Fatal("DSR receipt signature failed verification")
	}
	if tombs.StateFor("any-restored-row", "alice") != ErasureTombstoned {
		t.Fatal("subject erasure tombstone not persisted")
	}
	if s1.rows["bob"] != 2 {
		t.Fatal("erasure touched unrelated subject bob")
	}

	// Coverage latch trips when a store is unreachable.
	broken := &memSubjectStore{name: "audit-index", fail: errors.New("connection refused")}
	svcBroken := NewPrivacyDSRService(tombs, priv, s1, broken)
	if _, err := svcBroken.Execute(DSRRequest{RequestID: "r3", SubjectID: "bob", RequesterID: "dpo", RequesterIsOfficer: true, Action: "erase"}); !errors.Is(err, ErrDSRCoverageIncomplete) {
		t.Fatalf("expected ErrDSRCoverageIncomplete, got %v", err)
	}

	// Residual verification trips when a row survives erasure.
	leaky := &memSubjectStore{name: "leaky-store", rows: map[string]int{"bob": 2}, leakOne: true}
	svcLeaky := NewPrivacyDSRService(tombs, priv, leaky)
	if _, err := svcLeaky.Execute(DSRRequest{RequestID: "r4", SubjectID: "bob", RequesterID: "bob", Action: "erase"}); !errors.Is(err, ErrDSRResidualDetected) {
		t.Fatalf("expected ErrDSRResidualDetected, got %v", err)
	}
}
