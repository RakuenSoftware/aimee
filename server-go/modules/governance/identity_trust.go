package governance

import (
	"crypto/ed25519"
	"crypto/sha256"
	"encoding/base64"
	"encoding/hex"
	"errors"
	"fmt"
	"strings"
	"sync"
	"time"
)

// AgentIdentity uniquely identifies a registered agent in the fleet registry.
type AgentIdentity struct {
	AgentID    string    `json:"agent_id"`
	Role       string    `json:"role"`
	CertFP     string    `json:"cert_fingerprint"`
	Active     bool      `json:"active"`
	Registered time.Time `json:"registered_at"`
	RevokedAt  time.Time `json:"revoked_at,omitempty"`
}

// DelegationLink records one hop in a parent -> child agent delegation chain.
type DelegationLink struct {
	FromAgentID string
	ToAgentID   string
	Scopes      []string
	ExpiresAt   time.Time
}

// SignedExecutableArtifact binds an executable's SHA-256 digest and metadata
// to an Ed25519 governance signature.
type SignedExecutableArtifact struct {
	ArtifactID string `json:"artifact_id"`
	Version    string `json:"version"`
	SHA256     string `json:"sha256"`
	SignerID   string `json:"signer_id"`
	Signature  string `json:"signature"`
}

var (
	ErrAgentUnknownOrRevoked    = errors.New("governance: agent identity unknown or revoked")
	ErrDelegationDepthExceeded  = errors.New("governance: delegation chain depth exceeded")
	ErrDelegationCycleDetected  = errors.New("governance: delegation cycle detected")
	ErrDelegationScopeEscalated = errors.New("governance: child delegation link widened parent scopes")
	ErrDelegationExpired        = errors.New("governance: delegation link expired")
	ErrArtifactTrustFailed      = errors.New("governance: executable artifact signature or digest invalid")
)

// FleetRegistry tracks per-agent identities and verifies bounded delegation
// chains and signed executable artifacts.
type FleetRegistry struct {
	mu          sync.RWMutex
	agents      map[string]AgentIdentity
	maxDepth    int
	trustedKeys map[string]ed25519.PublicKey
}

func NewFleetRegistry(maxDelegationDepth int) *FleetRegistry {
	if maxDelegationDepth <= 0 {
		maxDelegationDepth = 4
	}
	return &FleetRegistry{
		agents:      make(map[string]AgentIdentity),
		maxDepth:    maxDelegationDepth,
		trustedKeys: make(map[string]ed25519.PublicKey),
	}
}

func (r *FleetRegistry) RegisterAgent(id AgentIdentity) {
	r.mu.Lock()
	id.Active = true
	r.agents[id.AgentID] = id
	r.mu.Unlock()
}

func (r *FleetRegistry) RevokeAgent(agentID string, now time.Time) {
	r.mu.Lock()
	if a, ok := r.agents[agentID]; ok {
		a.Active = false
		a.RevokedAt = now.UTC()
		r.agents[agentID] = a
	}
	r.mu.Unlock()
}

func (r *FleetRegistry) AddTrustedSigner(signerID string, pub ed25519.PublicKey) {
	r.mu.Lock()
	r.trustedKeys[signerID] = pub
	r.mu.Unlock()
}

// VerifyDelegationChain proves every agent in the chain is active in the fleet
// registry, depth is bounded, no cycles exist, no link is expired, and every
// child hop strictly narrows or preserves parent scopes (never widens).
func (r *FleetRegistry) VerifyDelegationChain(chain []DelegationLink, now time.Time) ([]string, error) {
	if len(chain) == 0 {
		return nil, ErrAgentUnknownOrRevoked
	}
	if len(chain) > r.maxDepth {
		return nil, ErrDelegationDepthExceeded
	}
	r.mu.RLock()
	defer r.mu.RUnlock()

	visited := make(map[string]bool)
	var parentScopes map[string]bool

	for i, link := range chain {
		if !link.ExpiresAt.IsZero() && now.After(link.ExpiresAt) {
			return nil, ErrDelegationExpired
		}
		from, ok1 := r.agents[link.FromAgentID]
		to, ok2 := r.agents[link.ToAgentID]
		if !ok1 || !from.Active || !ok2 || !to.Active {
			return nil, ErrAgentUnknownOrRevoked
		}
		if i == 0 {
			visited[link.FromAgentID] = true
		} else if chain[i-1].ToAgentID != link.FromAgentID {
			return nil, ErrAgentUnknownOrRevoked
		}
		if visited[link.ToAgentID] {
			return nil, ErrDelegationCycleDetected
		}
		visited[link.ToAgentID] = true

		curScopes := make(map[string]bool, len(link.Scopes))
		for _, sc := range link.Scopes {
			s := strings.TrimSpace(sc)
			if s == "" {
				continue
			}
			if parentScopes != nil && !parentScopes[s] {
				return nil, fmt.Errorf("%w: %q", ErrDelegationScopeEscalated, s)
			}
			curScopes[s] = true
		}
		parentScopes = curScopes
	}

	effective := make([]string, 0, len(parentScopes))
	for s := range parentScopes {
		effective = append(effective, s)
	}
	return effective, nil
}

func artifactSignPayload(a SignedExecutableArtifact) []byte {
	return []byte(a.ArtifactID + "|" + a.Version + "|" + strings.ToLower(a.SHA256) + "|" + a.SignerID)
}

func SignExecutableArtifact(artifactID, version, signerID string, binaryBytes []byte, priv ed25519.PrivateKey) SignedExecutableArtifact {
	sum := sha256.Sum256(binaryBytes)
	art := SignedExecutableArtifact{
		ArtifactID: artifactID,
		Version:    version,
		SHA256:     hex.EncodeToString(sum[:]),
		SignerID:   signerID,
	}
	art.Signature = base64.StdEncoding.EncodeToString(ed25519.Sign(priv, artifactSignPayload(art)))
	return art
}

// VerifyExecutableArtifact verifies signer trust, Ed25519 signature, and exact
// SHA-256 digest of the executable bytes fail-closed.
func (r *FleetRegistry) VerifyExecutableArtifact(art SignedExecutableArtifact, binaryBytes []byte) error {
	r.mu.RLock()
	pub, ok := r.trustedKeys[art.SignerID]
	r.mu.RUnlock()
	if !ok || len(pub) != ed25519.PublicKeySize {
		return ErrArtifactTrustFailed
	}
	sig, err := base64.StdEncoding.DecodeString(art.Signature)
	if err != nil || len(sig) != ed25519.SignatureSize {
		return ErrArtifactTrustFailed
	}
	if !ed25519.Verify(pub, artifactSignPayload(art), sig) {
		return ErrArtifactTrustFailed
	}
	sum := sha256.Sum256(binaryBytes)
	if !strings.EqualFold(hex.EncodeToString(sum[:]), art.SHA256) {
		return ErrArtifactTrustFailed
	}
	return nil
}
