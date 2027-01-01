package reverseengineering

import (
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"sort"
	"sync"
)

// Coverage expresses whether an inspection examined its complete declared scope.
// Missing coverage must remain "unknown" rather than defaulting to "complete".
type Coverage string

const (
	CoverageComplete Coverage = "complete"
	CoveragePartial  Coverage = "partial"
	CoverageUnknown  Coverage = "unknown"
)

// TargetIdentity binds an Evidence record to exact observed bytes.
type TargetIdentity struct {
	Path      string `json:"path"`
	SizeBytes int64  `json:"size_bytes"`
	SHA256    string `json:"sha256"`
	Format    string `json:"format"`
}

// Evidence is an immutable, content-addressed inspection record stamped as
// Tier-3 untrusted provenance so hostile binary content can never promote
// itself into authoritative memory.
type Evidence struct {
	EvidenceID     string         `json:"evidence_id"`
	Operation      string         `json:"operation"`
	ProvenanceTier string         `json:"provenance_tier"`
	Target         TargetIdentity `json:"target"`
	Coverage       Coverage       `json:"coverage"`
	Summary        map[string]any `json:"summary"`
	Observed       map[string]any `json:"observed"`
	Derived        map[string]any `json:"derived,omitempty"`
	Limitations    []string       `json:"limitations,omitempty"`
	Unknowns       []string       `json:"unknowns,omitempty"`
	RawBytes       int            `json:"-"`
}

// DeliveryNotice explains how to retrieve retained complete Evidence when the
// inline delivery budget caused a summary to be returned instead.
type DeliveryNotice struct {
	BudgetBytes             int64          `json:"budget_bytes"`
	BudgetSource            string         `json:"budget_source"`
	CompleteBytes           int            `json:"complete_bytes"`
	EstimatedCompleteTokens int            `json:"estimated_complete_tokens"`
	EvidenceID              string         `json:"evidence_id"`
	Retained                bool           `json:"retained"`
	Next                    map[string]any `json:"next"`
	Note                    string         `json:"note"`
}

// UnknownEntry tracks an explicit open or resolved investigation question.
type UnknownEntry struct {
	ID          string   `json:"unknown_id"`
	Question    string   `json:"question"`
	Status      string   `json:"status"` // "open" | "resolved"
	EvidenceIDs []string `json:"evidence_ids,omitempty"`
	Resolution  string   `json:"resolution,omitempty"`
	Revision    uint64   `json:"revision"`
}

const defaultLedgerMaxBytes = 64 * 1024 * 1024 // 64 MiB hard retention allowance

// EvidenceLedger owns retained Evidence and Unknown records under a strict
// memory ceiling with no silent eviction.
type EvidenceLedger struct {
	mu           sync.RWMutex
	maxBytes     int64
	usedBytes    int64
	records      map[string]*Evidence
	order        []string
	unknowns     map[string]*UnknownEntry
	unknownOrder []string
	nextUnknown  uint64
}

func NewEvidenceLedger(maxBytes int64) *EvidenceLedger {
	if maxBytes <= 0 {
		maxBytes = defaultLedgerMaxBytes
	}
	return &EvidenceLedger{
		maxBytes: maxBytes,
		records:  make(map[string]*Evidence),
		unknowns: make(map[string]*UnknownEntry),
	}
}

func computeEvidenceID(ev *Evidence) (string, []byte, error) {
	clone := *ev
	clone.EvidenceID = ""
	raw, err := json.Marshal(clone)
	if err != nil {
		return "", nil, err
	}
	sum := sha256.Sum256(raw)
	ev.EvidenceID = "ev_" + hex.EncodeToString(sum[:])
	full, err := json.Marshal(ev)
	if err != nil {
		return "", nil, err
	}
	ev.RawBytes = len(full)
	return ev.EvidenceID, full, nil
}

// Commit hashes, admits against the memory ceiling, and retains an Evidence record.
func (l *EvidenceLedger) Commit(ev *Evidence) ([]byte, *ErrorDetail) {
	if ev.ProvenanceTier == "" {
		ev.ProvenanceTier = "tier3_untrusted"
	}
	if ev.Coverage == "" {
		ev.Coverage = CoverageUnknown
	}
	id, full, err := computeEvidenceID(ev)
	if err != nil {
		return nil, &ErrorDetail{
			Category:    CategoryProviderOutcome,
			Code:        "evidence_marshal_failed",
			Operation:   ev.Operation,
			Message:     fmt.Sprintf("failed to serialize evidence: %v", err),
			RetryClass:  NeverRetry,
			Remediation: "Report the internal serialization failure.",
		}
	}

	l.mu.Lock()
	defer l.mu.Unlock()
	if existing, ok := l.records[id]; ok {
		existingRaw, _ := json.Marshal(existing)
		return existingRaw, nil
	}
	if l.usedBytes+int64(len(full)) > l.maxBytes {
		return nil, fixedCeilingError(
			ev.Operation,
			fmt.Sprintf("evidence retention ledger full (%d + %d > %d bytes); refusing silent eviction", l.usedBytes, len(full), l.maxBytes),
			"Export needed records with re.evidence (action=export) and clear the ledger with re.evidence (action=reset).",
			LimitDetail{
				Unit:          "bytes",
				Effective:     l.maxBytes,
				Default:       defaultLedgerMaxBytes,
				Minimum:       1024,
				Maximum:       l.maxBytes,
				RequiredValue: int64Ptr(l.usedBytes + int64(len(full))),
			},
		)
	}
	l.records[id] = ev
	l.order = append(l.order, id)
	l.usedBytes += int64(len(full))
	return full, nil
}

func (l *EvidenceLedger) Get(id string) (*Evidence, bool) {
	l.mu.RLock()
	defer l.mu.RUnlock()
	ev, ok := l.records[id]
	return ev, ok
}

func (l *EvidenceLedger) List() []map[string]any {
	l.mu.RLock()
	defer l.mu.RUnlock()
	out := make([]map[string]any, 0, len(l.order))
	for _, id := range l.order {
		ev := l.records[id]
		out = append(out, map[string]any{
			"evidence_id":     ev.EvidenceID,
			"operation":       ev.Operation,
			"provenance_tier": ev.ProvenanceTier,
			"coverage":        ev.Coverage,
			"target":          ev.Target,
			"bytes":           ev.RawBytes,
		})
	}
	return out
}

func (l *EvidenceLedger) Stats() map[string]any {
	l.mu.RLock()
	defer l.mu.RUnlock()
	return map[string]any{
		"records":    len(l.records),
		"unknowns":   len(l.unknowns),
		"used_bytes": l.usedBytes,
		"allowance":  l.maxBytes,
	}
}

func (l *EvidenceLedger) Reset() int {
	l.mu.Lock()
	defer l.mu.Unlock()
	n := len(l.records)
	l.records = make(map[string]*Evidence)
	l.order = nil
	l.unknowns = make(map[string]*UnknownEntry)
	l.unknownOrder = nil
	l.usedBytes = 0
	return n
}

func (l *EvidenceLedger) AddUnknown(question string, evidenceIDs []string) UnknownEntry {
	l.mu.Lock()
	defer l.mu.Unlock()
	l.nextUnknown++
	id := fmt.Sprintf("unk_%04d", l.nextUnknown)
	entry := &UnknownEntry{
		ID:          id,
		Question:    question,
		Status:      "open",
		EvidenceIDs: append([]string(nil), evidenceIDs...),
		Revision:    1,
	}
	l.unknowns[id] = entry
	l.unknownOrder = append(l.unknownOrder, id)
	return *entry
}

func (l *EvidenceLedger) ResolveUnknown(id, resolution string, evidenceIDs []string) (UnknownEntry, bool) {
	l.mu.Lock()
	defer l.mu.Unlock()
	entry, ok := l.unknowns[id]
	if !ok {
		return UnknownEntry{}, false
	}
	entry.Status = "resolved"
	entry.Resolution = resolution
	if len(evidenceIDs) > 0 {
		seen := make(map[string]bool, len(entry.EvidenceIDs))
		for _, eid := range entry.EvidenceIDs {
			seen[eid] = true
		}
		for _, eid := range evidenceIDs {
			if !seen[eid] {
				entry.EvidenceIDs = append(entry.EvidenceIDs, eid)
				seen[eid] = true
			}
		}
	}
	entry.Revision++
	return *entry, true
}

func (l *EvidenceLedger) ListUnknowns(statusFilter string) []UnknownEntry {
	l.mu.RLock()
	defer l.mu.RUnlock()
	out := make([]UnknownEntry, 0, len(l.unknownOrder))
	for _, id := range l.unknownOrder {
		u := l.unknowns[id]
		if statusFilter != "" && u.Status != statusFilter {
			continue
		}
		out = append(out, *u)
	}
	return out
}

// deliverEvidence commits Evidence and applies the delivery budget: complete
// payloads that fit (or when detail=="complete") return inline; oversized ones
// never fail and instead return summary + delivery paging instructions.
func (m *Module) deliverEvidence(ev *Evidence, detail string) (json.RawMessage, *ErrorDetail) {
	full, errDetail := m.ledger.Commit(ev)
	if errDetail != nil {
		return nil, errDetail
	}
	budget, budgetSrc, _ := m.settings.Effective(SettingDeliveryBudgetBytes)
	if detail == "summary" || (detail != "complete" && int64(len(full)) > budget) {
		notice := DeliveryNotice{
			BudgetBytes:             budget,
			BudgetSource:            budgetSrc,
			CompleteBytes:           len(full),
			EstimatedCompleteTokens: (len(full) + 2) / 3,
			EvidenceID:              ev.EvidenceID,
			Retained:                true,
			Next: map[string]any{
				"command": "re.evidence",
				"arguments": map[string]any{
					"action":      "page",
					"evidence_id": ev.EvidenceID,
					"offset":      0,
					"limit":       50,
				},
			},
			Note: "Complete Evidence is retained in the session ledger; use re.evidence to page fields or export the complete record.",
		}
		resp := map[string]any{
			"status":          "ok",
			"evidence_id":     ev.EvidenceID,
			"operation":       ev.Operation,
			"provenance_tier": ev.ProvenanceTier,
			"target":          ev.Target,
			"coverage":        ev.Coverage,
			"summary":         ev.Summary,
			"limitations":     ev.Limitations,
			"unknowns":        ev.Unknowns,
			"delivery":        notice,
		}
		raw, _ := json.Marshal(resp)
		return raw, nil
	}
	resp := map[string]any{
		"status":   "ok",
		"evidence": ev,
	}
	raw, _ := json.Marshal(resp)
	return raw, nil
}

// compareStringSets computes deterministic added/removed sets while keeping
// coverage honest (partial coverage never claims absence in the unexamined tail).
func compareStringSets(left, right []string) (added, removed []string, common int) {
	lset := make(map[string]bool, len(left))
	rset := make(map[string]bool, len(right))
	for _, s := range left {
		lset[s] = true
	}
	for _, s := range right {
		rset[s] = true
	}
	for s := range rset {
		if !lset[s] {
			added = append(added, s)
		} else {
			common++
		}
	}
	for s := range lset {
		if !rset[s] {
			removed = append(removed, s)
		}
	}
	sort.Strings(added)
	sort.Strings(removed)
	return added, removed, common
}
