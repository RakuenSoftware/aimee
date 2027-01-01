package responsecomposition

import (
	"errors"
	"testing"
)

func TestPersonaAuthorshipRequiredFallbackUnstyledAndReplayProtection(t *testing.T) {
	draft := "Fix race in OTLP flush."
	composer := NewPersonaComposer(
		map[string]string{"reviewer": "v2"},
		func(persona, ver, d string) (string, error) {
			return "[" + persona + "@" + ver + "] " + d, nil
		},
	)

	baseEv := AuthorshipEvidenceV1{
		Version:            1,
		Producer:           "delegates",
		Actor:              "alice",
		InvocationID:       "inv-10",
		Persona:            "reviewer",
		PersonaVersion:     "v2",
		AuthoringMode:      AuthoringPersonaRequired,
		Permissions:        []string{"git.commit"},
		DestinationBinding: "repo:aimee#branch:fix",
		OutputKind:         OutputKindCommitMessage,
		IdempotencyKey:     "idem-1",
		SourceDraft:        draft,
		SourceDigest:       DigestDraft(draft),
	}

	env, err := composer.Compose(baseEv)
	if err != nil {
		t.Fatalf("compose failed: %v", err)
	}
	if !env.PersonaTransformed || env.VoiceStatus != "applied" || env.OutputDigest != DigestDraft(env.OutputBody) {
		t.Fatalf("unexpected envelope: %+v", env)
	}

	// Reusing idempotency key with different content fails closed.
	mutEv := baseEv
	mutEv.SourceDraft = "Tampered message"
	mutEv.SourceDigest = DigestDraft(mutEv.SourceDraft)
	if _, err := composer.Compose(mutEv); !errors.Is(err, ErrAuthorshipReplayConflict) {
		t.Fatalf("expected ErrAuthorshipReplayConflict, got %v", err)
	}

	// Forged actor override fails closed.
	forged := baseEv
	forged.IdempotencyKey = "idem-2"
	forged.ClaimedActorOverride = "mallory"
	if _, err := composer.Compose(forged); !errors.Is(err, ErrAuthorshipEvidenceInvalid) {
		t.Fatalf("expected ErrAuthorshipEvidenceInvalid, got %v", err)
	}

	// Missing persona in persona_required denies (no silent fallback to engineer).
	missingP := baseEv
	missingP.IdempotencyKey = "idem-3"
	missingP.Persona = ""
	if _, err := composer.Compose(missingP); !errors.Is(err, ErrAuthorshipPersonaMissing) {
		t.Fatalf("expected ErrAuthorshipPersonaMissing, got %v", err)
	}

	// Unauthorized unstyled_compat denies; authorized unstyled_compat preserves exact draft.
	unauth := baseEv
	unauth.IdempotencyKey = "idem-4"
	unauth.AuthoringMode = AuthoringUnstyledCompat
	unauth.AuthorizedUnstyled = false
	if _, err := composer.Compose(unauth); !errors.Is(err, ErrAuthorshipUnstyledForbidden) {
		t.Fatalf("expected ErrAuthorshipUnstyledForbidden, got %v", err)
	}
	unauth.IdempotencyKey = "idem-5"
	unauth.AuthorizedUnstyled = true
	unstyledEnv, err := composer.Compose(unauth)
	if err != nil || unstyledEnv.Persona != "none" || unstyledEnv.VoiceStatus != "not_requested" || unstyledEnv.OutputBody != draft {
		t.Fatalf("unexpected unstyled envelope: %+v err=%v", unstyledEnv, err)
	}

	// Voice provider failure preserves exact draft with fallback_used & PersonaTransformed=false.
	failComposer := NewPersonaComposer(
		map[string]string{"reviewer": "v2"},
		func(string, string, string) (string, error) { return "", errors.New("timeout") },
	)
	fbEnv, err := failComposer.Compose(baseEv)
	if err != nil || fbEnv.VoiceStatus != "fallback_used" || fbEnv.PersonaTransformed || fbEnv.OutputBody != draft {
		t.Fatalf("unexpected fallback envelope: %+v err=%v", fbEnv, err)
	}

	// execution-policy denial blocks effect even when composition succeeded.
	applied := false
	err = ApplyWithExecutionPolicy(env, env.DestinationBinding,
		func(AuthoredEnvelopeV1) error { return errors.New("policy blocked") },
		func(string) error { applied = true; return nil },
	)
	if !errors.Is(err, ErrAuthorshipPolicyDenied) || applied {
		t.Fatalf("expected execution-policy block, applied=%v err=%v", applied, err)
	}
}
