package governance

import (
	"crypto/ed25519"
	"crypto/sha256"
	"encoding/base64"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"sync"
	"time"
)

// VerdictRecord is one immutable, hash-chained enforcement verdict in the WORM
// governance trust anchor.
type VerdictRecord struct {
	Seq       uint64    `json:"seq"`
	Timestamp time.Time `json:"timestamp"`
	Actor     string    `json:"actor"`
	Action    string    `json:"action"`
	Target    string    `json:"target"`
	Gate      string    `json:"gate"`
	Verdict   string    `json:"verdict"` // allow | deny
	PolicyRev string    `json:"policy_rev"`
	Reason    string    `json:"reason,omitempty"`
	PrevHash  string    `json:"prev_hash"`
	Hash      string    `json:"hash"`
}

// AttestationBundle is an externally verifiable Ed25519-signed snapshot of a
// WORM enforcement verdict range.
type AttestationBundle struct {
	BundleVersion int             `json:"bundle_version"`
	GeneratedAt   time.Time       `json:"generated_at"`
	FirstSeq      uint64          `json:"first_seq"`
	LastSeq       uint64          `json:"last_seq"`
	HeadHash      string          `json:"head_hash"`
	Records       []VerdictRecord `json:"records"`
	Signature     string          `json:"signature"`
}

var (
	ErrAttestationChainBroken = errors.New("governance: WORM verdict hash chain verification failed")
	ErrAttestationBadSig      = errors.New("governance: attestation bundle signature invalid")
)

func computeVerdictHash(rec VerdictRecord) string {
	copyRec := rec
	copyRec.Hash = ""
	raw, _ := json.Marshal(copyRec)
	sum := sha256.Sum256(raw)
	return hex.EncodeToString(sum[:])
}

// WORMAttestationLog maintains an append-only hash-chained ledger of
// governance enforcement verdicts and mints verifiable Ed25519 attestation bundles.
type WORMAttestationLog struct {
	mu      sync.Mutex
	records []VerdictRecord
}

func NewWORMAttestationLog() *WORMAttestationLog {
	return &WORMAttestationLog{}
}

func (l *WORMAttestationLog) Append(actor, action, target, gate, verdict, policyRev, reason string, now time.Time) VerdictRecord {
	l.mu.Lock()
	defer l.mu.Unlock()
	prevHash := "genesis"
	seq := uint64(1)
	if n := len(l.records); n > 0 {
		prevHash = l.records[n-1].Hash
		seq = l.records[n-1].Seq + 1
	}
	rec := VerdictRecord{
		Seq:       seq,
		Timestamp: now.UTC(),
		Actor:     actor,
		Action:    action,
		Target:    target,
		Gate:      gate,
		Verdict:   verdict,
		PolicyRev: policyRev,
		Reason:    reason,
		PrevHash:  prevHash,
	}
	rec.Hash = computeVerdictHash(rec)
	l.records = append(l.records, rec)
	return rec
}

func (l *WORMAttestationLog) ExportSignedBundle(priv ed25519.PrivateKey, now time.Time) (AttestationBundle, error) {
	l.mu.Lock()
	recs := make([]VerdictRecord, len(l.records))
	copy(recs, l.records)
	l.mu.Unlock()

	if len(recs) == 0 {
		return AttestationBundle{}, fmt.Errorf("governance: cannot attest empty verdict log")
	}
	b := AttestationBundle{
		BundleVersion: 1,
		GeneratedAt:   now.UTC(),
		FirstSeq:      recs[0].Seq,
		LastSeq:       recs[len(recs)-1].Seq,
		HeadHash:      recs[len(recs)-1].Hash,
		Records:       recs,
	}
	raw, err := json.Marshal(b)
	if err != nil {
		return AttestationBundle{}, err
	}
	b.Signature = base64.StdEncoding.EncodeToString(ed25519.Sign(priv, raw))
	return b, nil
}

// VerifyAttestationBundle verifies both the Ed25519 signature and the full
// SHA-256 hash chain across every verdict record in the bundle.
func VerifyAttestationBundle(b AttestationBundle, pub ed25519.PublicKey) error {
	if len(pub) != ed25519.PublicKeySize || b.Signature == "" || len(b.Records) == 0 {
		return ErrAttestationBadSig
	}
	sig, err := base64.StdEncoding.DecodeString(b.Signature)
	if err != nil || len(sig) != ed25519.SignatureSize {
		return ErrAttestationBadSig
	}
	unsigned := b
	unsigned.Signature = ""
	raw, err := json.Marshal(unsigned)
	if err != nil || !ed25519.Verify(pub, raw, sig) {
		return ErrAttestationBadSig
	}
	prev := "genesis"
	for i, r := range b.Records {
		if r.Seq != uint64(i+1) || r.PrevHash != prev || computeVerdictHash(r) != r.Hash {
			return ErrAttestationChainBroken
		}
		prev = r.Hash
	}
	if prev != b.HeadHash {
		return ErrAttestationChainBroken
	}
	return nil
}
