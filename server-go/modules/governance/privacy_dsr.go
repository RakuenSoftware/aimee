package governance

import (
	"crypto/ed25519"
	"encoding/base64"
	"encoding/json"
	"errors"
	"fmt"
	"strings"
	"time"
)

// SubjectStoreAdapter represents one persisted store registered in the privacy
// data-subject rights registry.
type SubjectStoreAdapter interface {
	StoreName() string
	CountSubjectRows(subjectID string) (int, error)
	EraseSubjectRows(subjectID string) (int, error)
}

// DSRRequest describes a data-subject rights dry-run, erasure, or restriction.
type DSRRequest struct {
	RequestID          string
	SubjectID          string
	RequesterID        string
	RequesterIsOfficer bool
	Action             string // "dry_run" | "erase" | "restrict"
	Reason             string
}

// DSRStoreOutcome records per-store counts and residual verification results.
type DSRStoreOutcome struct {
	Store        string `json:"store"`
	MatchedRows  int    `json:"matched_rows"`
	ErasedRows   int    `json:"erased_rows"`
	ResidualRows int    `json:"residual_rows"`
	Error        string `json:"error,omitempty"`
}

// DSRReceipt is the signed attestation receipt emitted once the coverage latch
// and residual verification succeed.
type DSRReceipt struct {
	RequestID     string            `json:"request_id"`
	SubjectID     string            `json:"subject_id"`
	Action        string            `json:"action"`
	CompletedAt   time.Time         `json:"completed_at"`
	CoverageAllOK bool              `json:"coverage_all_ok"`
	ResidualZero  bool              `json:"residual_zero"`
	StoreOutcomes []DSRStoreOutcome `json:"store_outcomes"`
	Signature     string            `json:"signature,omitempty"`
}

var (
	ErrDSRUnauthorized       = errors.New("privacy: requester is neither subject nor privacy officer")
	ErrDSRCoverageIncomplete = errors.New("privacy: coverage latch tripped — one or more stores failed")
	ErrDSRResidualDetected   = errors.New("privacy: residual verification found surviving subject rows")
	ErrDSRUnsupportedAction  = errors.New("privacy: unsupported DSR action")
)

// PrivacyDSRService implements optional data-subject rights over every
// registered Aimee persistence store, backed by durable erasure tombstones
// and signed receipts.
type PrivacyDSRService struct {
	stores     []SubjectStoreAdapter
	tombstones *ErasureTombstoneStore
	signingKey ed25519.PrivateKey
	now        func() time.Time
}

func NewPrivacyDSRService(tombstones *ErasureTombstoneStore, signingKey ed25519.PrivateKey, stores ...SubjectStoreAdapter) *PrivacyDSRService {
	return &PrivacyDSRService{
		stores:     stores,
		tombstones: tombstones,
		signingKey: signingKey,
		now:        time.Now,
	}
}

func authorizeDSR(req DSRRequest) error {
	if strings.TrimSpace(req.SubjectID) == "" || strings.TrimSpace(req.RequesterID) == "" {
		return ErrDSRUnauthorized
	}
	if req.RequesterIsOfficer || req.RequesterID == req.SubjectID {
		return nil
	}
	return ErrDSRUnauthorized
}

func (s *PrivacyDSRService) signReceipt(r *DSRReceipt) error {
	if len(s.signingKey) != ed25519.PrivateKeySize {
		return nil
	}
	copyRec := *r
	copyRec.Signature = ""
	raw, err := json.Marshal(copyRec)
	if err != nil {
		return err
	}
	r.Signature = base64.StdEncoding.EncodeToString(ed25519.Sign(s.signingKey, raw))
	return nil
}

// VerifyDSRReceipt verifies a signed DSRReceipt against the privacy signing public key.
func VerifyDSRReceipt(r DSRReceipt, pub ed25519.PublicKey) bool {
	sig, err := base64.StdEncoding.DecodeString(r.Signature)
	if err != nil || len(sig) != ed25519.SignatureSize || len(pub) != ed25519.PublicKeySize {
		return false
	}
	copyRec := r
	copyRec.Signature = ""
	raw, err := json.Marshal(copyRec)
	if err != nil {
		return false
	}
	return ed25519.Verify(pub, raw, sig)
}

// Execute runs dry-run planning, restriction, or durable tombstoned erasure
// with strict coverage latch and post-erasure residual verification.
func (s *PrivacyDSRService) Execute(req DSRRequest) (DSRReceipt, error) {
	if err := authorizeDSR(req); err != nil {
		return DSRReceipt{}, err
	}
	if len(s.stores) == 0 {
		return DSRReceipt{}, ErrDSRCoverageIncomplete
	}
	now := s.now().UTC()
	receipt := DSRReceipt{
		RequestID:     req.RequestID,
		SubjectID:     req.SubjectID,
		Action:        req.Action,
		CompletedAt:   now,
		CoverageAllOK: true,
		ResidualZero:  true,
		StoreOutcomes: make([]DSRStoreOutcome, 0, len(s.stores)),
	}

	switch req.Action {
	case "dry_run":
		for _, st := range s.stores {
			cnt, err := st.CountSubjectRows(req.SubjectID)
			oc := DSRStoreOutcome{Store: st.StoreName(), MatchedRows: cnt, ResidualRows: cnt}
			if err != nil {
				oc.Error = err.Error()
				receipt.CoverageAllOK = false
			}
			if cnt > 0 {
				receipt.ResidualZero = false
			}
			receipt.StoreOutcomes = append(receipt.StoreOutcomes, oc)
		}
		if !receipt.CoverageAllOK {
			return receipt, ErrDSRCoverageIncomplete
		}
		_ = s.signReceipt(&receipt)
		return receipt, nil

	case "restrict":
		if s.tombstones != nil {
			s.tombstones.TombstoneSubject(req.SubjectID, ErasureRestricted, req.Reason, now)
		}
		for _, st := range s.stores {
			cnt, err := st.CountSubjectRows(req.SubjectID)
			oc := DSRStoreOutcome{Store: st.StoreName(), MatchedRows: cnt}
			if err != nil {
				oc.Error = err.Error()
				receipt.CoverageAllOK = false
			}
			receipt.StoreOutcomes = append(receipt.StoreOutcomes, oc)
		}
		if !receipt.CoverageAllOK {
			return receipt, ErrDSRCoverageIncomplete
		}
		_ = s.signReceipt(&receipt)
		return receipt, nil

	case "erase":
		// Record durable tombstone FIRST so backup restores cannot resurrect erased subject data.
		if s.tombstones != nil {
			s.tombstones.TombstoneSubject(req.SubjectID, ErasureTombstoned, req.Reason, now)
		}
		for _, st := range s.stores {
			before, err := st.CountSubjectRows(req.SubjectID)
			oc := DSRStoreOutcome{Store: st.StoreName(), MatchedRows: before}
			if err != nil {
				oc.Error = err.Error()
				receipt.CoverageAllOK = false
				receipt.ResidualZero = false
				receipt.StoreOutcomes = append(receipt.StoreOutcomes, oc)
				continue
			}
			erased, err := st.EraseSubjectRows(req.SubjectID)
			oc.ErasedRows = erased
			if err != nil {
				oc.Error = err.Error()
				receipt.CoverageAllOK = false
				receipt.ResidualZero = false
				receipt.StoreOutcomes = append(receipt.StoreOutcomes, oc)
				continue
			}
			after, err := st.CountSubjectRows(req.SubjectID)
			oc.ResidualRows = after
			if err != nil {
				oc.Error = err.Error()
				receipt.CoverageAllOK = false
				receipt.ResidualZero = false
			} else if after != 0 {
				receipt.ResidualZero = false
			}
			receipt.StoreOutcomes = append(receipt.StoreOutcomes, oc)
		}
		if !receipt.CoverageAllOK {
			return receipt, ErrDSRCoverageIncomplete
		}
		if !receipt.ResidualZero {
			return receipt, ErrDSRResidualDetected
		}
		_ = s.signReceipt(&receipt)
		return receipt, nil

	default:
		return DSRReceipt{}, fmt.Errorf("%w: %q", ErrDSRUnsupportedAction, req.Action)
	}
}
