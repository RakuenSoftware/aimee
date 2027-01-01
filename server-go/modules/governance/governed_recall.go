package governance

import (
	"sync"
	"time"
)

// ErasureState tracks durable erasure status so backup restores cannot
// resurrect deleted memories or subjects.
type ErasureState string

const (
	ErasureActive     ErasureState = "active"
	ErasureTombstoned ErasureState = "tombstoned"
	ErasureRestricted ErasureState = "restricted"
)

// ErasureTombstone records a durable, restore-surviving erasure marker.
type ErasureTombstone struct {
	RecordID  string       `json:"record_id,omitempty"`
	SubjectID string       `json:"subject_id,omitempty"`
	State     ErasureState `json:"state"`
	Reason    string       `json:"reason"`
	CreatedAt time.Time    `json:"created_at"`
}

// ErasureTombstoneStore holds durable record- and subject-level tombstones.
// Even if a backup restore replays old rows, consulting this store at write
// and recall time prevents resurrection.
type ErasureTombstoneStore struct {
	mu       sync.RWMutex
	records  map[string]ErasureTombstone
	subjects map[string]ErasureTombstone
}

func NewErasureTombstoneStore() *ErasureTombstoneStore {
	return &ErasureTombstoneStore{
		records:  make(map[string]ErasureTombstone),
		subjects: make(map[string]ErasureTombstone),
	}
}

func (s *ErasureTombstoneStore) TombstoneRecord(recordID, reason string, now time.Time) {
	s.mu.Lock()
	s.records[recordID] = ErasureTombstone{
		RecordID:  recordID,
		State:     ErasureTombstoned,
		Reason:    reason,
		CreatedAt: now.UTC(),
	}
	s.mu.Unlock()
}

func (s *ErasureTombstoneStore) TombstoneSubject(subjectID string, state ErasureState, reason string, now time.Time) {
	s.mu.Lock()
	s.subjects[subjectID] = ErasureTombstone{
		SubjectID: subjectID,
		State:     state,
		Reason:    reason,
		CreatedAt: now.UTC(),
	}
	s.mu.Unlock()
}

func (s *ErasureTombstoneStore) StateFor(recordID, subjectID string) ErasureState {
	s.mu.RLock()
	defer s.mu.RUnlock()
	if t, ok := s.records[recordID]; ok {
		return t.State
	}
	if subjectID != "" {
		if t, ok := s.subjects[subjectID]; ok {
			return t.State
		}
	}
	return ErasureActive
}

// RecallCandidate is one memory candidate considered during governed recall.
type RecallCandidate struct {
	ID         string
	SubjectID  string
	ScopeKey   string
	Category   ProvenanceCategory
	Content    string
	Score      float64
	AsAnchor   bool
	HighStakes bool
}

// RecallDecisionRecord captures the auditable per-candidate verdict produced
// by the governed recall release gate.
type RecallDecisionRecord struct {
	CandidateID     string         `json:"candidate_id"`
	ProvenanceTier  ProvenanceTier `json:"provenance_tier"`
	ScopeAuthorized bool           `json:"scope_authorized"`
	ErasureState    ErasureState   `json:"erasure_state"`
	Included        bool           `json:"included"`
	RenderedAsData  bool           `json:"rendered_as_data"`
	ExclusionReason string         `json:"exclusion_reason,omitempty"`
	Score           float64        `json:"score"`
	PolicyRev       string         `json:"policy_rev"`
}

// GovernedRecallResult returns both the admitted payloads and the complete
// per-candidate decision ledger (every considered candidate has a record).
type GovernedRecallResult struct {
	PolicyRev string                 `json:"policy_rev"`
	Admitted  []RecallCandidate      `json:"admitted"`
	Decisions []RecallDecisionRecord `json:"decisions"`
}

// EvaluateGovernedRecall applies scope re-authorization, durable erasure
// tombstones, and provenance-tier anchor/envelope gates to every candidate and
// emits one RecallDecisionRecord per candidate.
func EvaluateGovernedRecall(
	policyRev string,
	authorizedScopes map[string]struct{},
	tombstones *ErasureTombstoneStore,
	candidates []RecallCandidate,
) GovernedRecallResult {
	res := GovernedRecallResult{
		PolicyRev: policyRev,
		Admitted:  make([]RecallCandidate, 0, len(candidates)),
		Decisions: make([]RecallDecisionRecord, 0, len(candidates)),
	}
	for _, c := range candidates {
		tier := TierForCategory(c.Category)
		_, scopeOK := authorizedScopes[c.ScopeKey]
		erasure := ErasureActive
		if tombstones != nil {
			erasure = tombstones.StateFor(c.ID, c.SubjectID)
		}

		dec := RecallDecisionRecord{
			CandidateID:     c.ID,
			ProvenanceTier:  tier,
			ScopeAuthorized: scopeOK,
			ErasureState:    erasure,
			Score:           c.Score,
			PolicyRev:       policyRev,
		}

		switch {
		case erasure != ErasureActive:
			dec.Included = false
			dec.ExclusionReason = "erased_or_restricted:" + string(erasure)
		case !scopeOK:
			dec.Included = false
			dec.ExclusionReason = "scope_reauthorization_denied"
		case c.AsAnchor && !IsMainAnchorEligible(tier, c.HighStakes):
			dec.Included = false
			dec.ExclusionReason = "provenance_tier_ineligible_for_anchor"
		default:
			dec.Included = true
			admitted := c
			if tier == Tier3Untrusted {
				dec.RenderedAsData = true
				admitted.Content = RenderTier3Envelope(c.ID, c.Category, c.Content)
			}
			res.Admitted = append(res.Admitted, admitted)
		}
		res.Decisions = append(res.Decisions, dec)
	}
	return res
}
