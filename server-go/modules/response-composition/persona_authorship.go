package responsecomposition

import (
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"fmt"
	"strings"
	"sync"
)

const AuthorshipEnvelopeVersion = 1

type AuthoringMode string

const (
	AuthoringPersonaRequired AuthoringMode = "persona_required"
	AuthoringUnstyledCompat  AuthoringMode = "unstyled_compat"
)

type AuthoredOutputKind string

const (
	OutputKindCommitMessage AuthoredOutputKind = "commit_message"
	OutputKindPRBody        AuthoredOutputKind = "pr_body"
	OutputKindDocument      AuthoredOutputKind = "document"
	OutputKindReview        AuthoredOutputKind = "review_artifact"
)

// AuthorshipEvidenceV1 is the immutable delegate-resolved provenance bundle
// verified before any persona voice transformation or side-effect application.
type AuthorshipEvidenceV1 struct {
	Version                int                `json:"version"`
	Producer               string             `json:"producer"`
	Actor                  string             `json:"actor"`
	InvocationID           string             `json:"invocation_id"`
	Persona                string             `json:"persona"`
	PersonaVersion         string             `json:"persona_version"`
	AuthoringMode          AuthoringMode      `json:"authoring_mode"`
	AuthorizedUnstyled     bool               `json:"authorized_unstyled"`
	Permissions            []string           `json:"permissions"`
	DestinationBinding     string             `json:"destination_binding"`
	OutputKind             AuthoredOutputKind `json:"output_kind"`
	IdempotencyKey         string             `json:"idempotency_key"`
	SourceDraft            string             `json:"source_draft"`
	SourceDigest           string             `json:"source_digest"`
	ClaimedActorOverride   string             `json:"claimed_actor_override,omitempty"`
	ClaimedPersonaOverride string             `json:"claimed_persona_override,omitempty"`
}

// AuthoredEnvelopeV1 is the verified composition output handed to execution-policy.
type AuthoredEnvelopeV1 struct {
	Version            int                `json:"version"`
	Actor              string             `json:"actor"`
	InvocationID       string             `json:"invocation_id"`
	Persona            string             `json:"persona"`
	PersonaVersion     string             `json:"persona_version"`
	VoiceStatus        string             `json:"voice_status"` // applied | fallback_used | not_requested
	PersonaTransformed bool               `json:"persona_transformed"`
	DestinationBinding string             `json:"destination_binding"`
	OutputKind         AuthoredOutputKind `json:"output_kind"`
	IdempotencyKey     string             `json:"idempotency_key"`
	SourceDigest       string             `json:"source_digest"`
	OutputDigest       string             `json:"output_digest"`
	OutputBody         string             `json:"output_body"`
	Permissions        []string           `json:"permissions"`
}

var (
	ErrAuthorshipVersionUnsupported = errors.New("response-composition: unsupported authorship envelope version")
	ErrAuthorshipEvidenceInvalid    = errors.New("response-composition: forged, missing, or mismatched authorship evidence")
	ErrAuthorshipPersonaMissing     = errors.New("response-composition: persona_required missing trusted persona/version")
	ErrAuthorshipUnstyledForbidden  = errors.New("response-composition: unauthorized unstyled_compat declaration")
	ErrAuthorshipDigestMismatch     = errors.New("response-composition: source draft digest mismatch")
	ErrAuthorshipReplayConflict     = errors.New("response-composition: idempotency key reused with different content or destination")
	ErrAuthorshipOutputKindUnknown  = errors.New("response-composition: unsupported authored output kind")
	ErrAuthorshipPolicyDenied       = errors.New("response-composition: execution-policy denied side effect")
)

func DigestDraft(s string) string {
	sum := sha256.Sum256([]byte(s))
	return hex.EncodeToString(sum[:])
}

func validOutputKind(k AuthoredOutputKind) bool {
	switch k {
	case OutputKindCommitMessage, OutputKindPRBody, OutputKindDocument, OutputKindReview:
		return true
	default:
		return false
	}
}

// VoiceTransformFn transforms a canonical draft into a persona voice at most once.
type VoiceTransformFn func(persona, personaVersion, draft string) (string, error)

// PersonaComposer validates AuthorshipEvidenceV1, enforces replay/idempotency
// invariants, applies optional single-shot voice transformation with honest
// fallback provenance, and hands off to execution-policy.
type PersonaComposer struct {
	mu              sync.Mutex
	knownPersonas   map[string]string // persona -> expected version
	seenIdempotency map[string]string // key -> "dest|sourceDigest"
	transform       VoiceTransformFn
}

func NewPersonaComposer(knownPersonas map[string]string, transform VoiceTransformFn) *PersonaComposer {
	kp := make(map[string]string, len(knownPersonas))
	for k, v := range knownPersonas {
		kp[k] = v
	}
	return &PersonaComposer{
		knownPersonas:   kp,
		seenIdempotency: make(map[string]string),
		transform:       transform,
	}
}

func (c *PersonaComposer) Compose(ev AuthorshipEvidenceV1) (AuthoredEnvelopeV1, error) {
	if ev.Version != AuthorshipEnvelopeVersion {
		return AuthoredEnvelopeV1{}, fmt.Errorf("%w: %d", ErrAuthorshipVersionUnsupported, ev.Version)
	}
	if !validOutputKind(ev.OutputKind) {
		return AuthoredEnvelopeV1{}, fmt.Errorf("%w: %q", ErrAuthorshipOutputKindUnknown, ev.OutputKind)
	}
	if strings.TrimSpace(ev.Producer) == "" ||
		strings.TrimSpace(ev.Actor) == "" ||
		strings.TrimSpace(ev.InvocationID) == "" ||
		strings.TrimSpace(ev.DestinationBinding) == "" ||
		strings.TrimSpace(ev.IdempotencyKey) == "" ||
		len(ev.Permissions) == 0 {
		return AuthoredEnvelopeV1{}, ErrAuthorshipEvidenceInvalid
	}
	// Caller cannot override actor or persona alongside trusted evidence.
	if ev.ClaimedActorOverride != "" && ev.ClaimedActorOverride != ev.Actor {
		return AuthoredEnvelopeV1{}, ErrAuthorshipEvidenceInvalid
	}
	if ev.ClaimedPersonaOverride != "" && ev.ClaimedPersonaOverride != ev.Persona {
		return AuthoredEnvelopeV1{}, ErrAuthorshipEvidenceInvalid
	}
	if DigestDraft(ev.SourceDraft) != ev.SourceDigest {
		return AuthoredEnvelopeV1{}, ErrAuthorshipDigestMismatch
	}

	// Idempotency & cross-destination replay protection.
	fp := ev.DestinationBinding + "|" + ev.Actor + "|" + ev.SourceDigest
	c.mu.Lock()
	if prev, exists := c.seenIdempotency[ev.IdempotencyKey]; exists && prev != fp {
		c.mu.Unlock()
		return AuthoredEnvelopeV1{}, ErrAuthorshipReplayConflict
	}
	c.seenIdempotency[ev.IdempotencyKey] = fp
	c.mu.Unlock()

	permsCopy := make([]string, len(ev.Permissions))
	copy(permsCopy, ev.Permissions)

	switch ev.AuthoringMode {
	case AuthoringUnstyledCompat:
		if !ev.AuthorizedUnstyled {
			return AuthoredEnvelopeV1{}, ErrAuthorshipUnstyledForbidden
		}
		return AuthoredEnvelopeV1{
			Version:            AuthorshipEnvelopeVersion,
			Actor:              ev.Actor,
			InvocationID:       ev.InvocationID,
			Persona:            "none",
			PersonaVersion:     "",
			VoiceStatus:        "not_requested",
			PersonaTransformed: false,
			DestinationBinding: ev.DestinationBinding,
			OutputKind:         ev.OutputKind,
			IdempotencyKey:     ev.IdempotencyKey,
			SourceDigest:       ev.SourceDigest,
			OutputDigest:       ev.SourceDigest,
			OutputBody:         ev.SourceDraft,
			Permissions:        permsCopy,
		}, nil

	case AuthoringPersonaRequired:
		expectedVer, ok := c.knownPersonas[ev.Persona]
		if !ok || ev.Persona == "" || ev.PersonaVersion == "" || ev.PersonaVersion != expectedVer {
			return AuthoredEnvelopeV1{}, ErrAuthorshipPersonaMissing
		}
		body := ev.SourceDraft
		voiceStatus := "fallback_used"
		transformed := false
		if c.transform != nil {
			styled, err := c.transform(ev.Persona, ev.PersonaVersion, ev.SourceDraft)
			if err == nil && strings.TrimSpace(styled) != "" {
				body = styled
				voiceStatus = "applied"
				transformed = true
			}
		}
		return AuthoredEnvelopeV1{
			Version:            AuthorshipEnvelopeVersion,
			Actor:              ev.Actor,
			InvocationID:       ev.InvocationID,
			Persona:            ev.Persona,
			PersonaVersion:     ev.PersonaVersion,
			VoiceStatus:        voiceStatus,
			PersonaTransformed: transformed,
			DestinationBinding: ev.DestinationBinding,
			OutputKind:         ev.OutputKind,
			IdempotencyKey:     ev.IdempotencyKey,
			SourceDigest:       ev.SourceDigest,
			OutputDigest:       DigestDraft(body),
			OutputBody:         body,
			Permissions:        permsCopy,
		}, nil

	default:
		return AuthoredEnvelopeV1{}, ErrAuthorshipEvidenceInvalid
	}
}

// ApplyWithExecutionPolicy verifies destination & digest match and invokes
// execution-policy before applying the exact authorized payload bytes.
func ApplyWithExecutionPolicy(
	env AuthoredEnvelopeV1,
	targetDestination string,
	policyCheck func(AuthoredEnvelopeV1) error,
	apply func(body string) error,
) error {
	if env.Version != AuthorshipEnvelopeVersion {
		return ErrAuthorshipVersionUnsupported
	}
	if env.DestinationBinding != targetDestination || DigestDraft(env.OutputBody) != env.OutputDigest {
		return ErrAuthorshipDigestMismatch
	}
	if policyCheck != nil {
		if err := policyCheck(env); err != nil {
			return fmt.Errorf("%w: %v", ErrAuthorshipPolicyDenied, err)
		}
	}
	return apply(env.OutputBody)
}
