# Persona-authored outputs: Go composition residual

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Lifecycle history:** Restored 2026-08-16 by corrective PR #2724 after rejection #2688 (`docs/proposals/REJECTION_AUDIT_2026-08-15.md`).

**Archived parents:** [`persona-authored-outputs.md`](../done/persona-authored-outputs.md) and [`persona-authored-outputs.plan.md`](../done/persona-authored-outputs.plan.md)

## Current codebase state

- Go `response-composition` (`server-go/modules/response-composition/response_composition.go`, `docs/modules/response-composition.md`) currently ships only the bounded deduplication-key stage (`RKEY`/`COMP`); broader response finalization and persona-authored envelope composition are explicitly marked as the next relocation boundary and remain unimplemented.
- Go `delegates` (`server-go/modules/delegates/`) owns the supervised `delegate-invocation` v2 contract; Go `execution-policy` (`server-go/modules/execution-policy/`) owns action authorization; Go `git` (`server-go/modules/git/`) and `workflows` (`server-go/modules/workflows/`) own Git and workflow operations.
- Legacy C commit, PR, document, and review-artifact callers still carry persona names informally without a single immutable, provenance-bearing composition envelope.

## Why

An agent can produce a commit message, PR body, document, or review artifact through several call paths. A persona name in a prompt is not proof of who authored the result, and a legacy caller can lose or replace that name without preserving the actor, permission decision, source digest, or voice outcome.

The fix is to make Go `response-composition` return one immutable, provenance-bearing envelope over the event bus, then require the effect owner to authorize and apply that exact envelope via `execution-policy`. Voice is presentation; it must never become authority. Missing identity evidence, impersonation, replay, and action denial fail closed, while an optional voice transform may fall back to the caller's exact draft without inventing authorship.

## Ownership and Module Doctrine boundaries

- **Go [`response-composition`](../../modules/response-composition.md) (`server-go/modules/response-composition/`):** Sole owner of authored envelope validation, persona voice application (calling inference only via governed `egress` / routed stages if needed, never directly), source/output digest binding, and the typed composition result.
- **Go [`delegates`](../../modules/delegates.md) (`server-go/modules/delegates/`):** Resolves one immutable `AuthorshipEvidenceV1` value for an invocation (role/persona eligibility + complete effective permission set); downstream callers never recompute either.
- **Go [`execution-policy`](../../modules/execution-policy.md) (`server-go/modules/execution-policy/`):** Final authorization owner for every commit, PR create/update, publication, or review effect. Composition cannot grant an effect merely by returning content.
- **`git`, `workflows`, `gateway`, and legacy C adapters:** Consume the Go result over the bus. They may encode, transport, and apply an allowed envelope, but cannot choose its actor or persona, restyle it, rewrite its provenance, downgrade its version, or turn a denial into an allow.
- **`audit` (`docs/modules/audit.md`):** Records bounded composition and action decisions via the event bus without inferring missing identity or repairing incomplete envelopes.

## Versioned contracts

### `AuthorshipEvidenceV1`

Resolved once by Go `delegates` (or an authenticated human ingress for operator-authored compatibility traffic):

- `schema_version: 1`, admitted producer identity, invocation/correlation identity, and actor principal;
- effective persona identity and persona-definition version, or explicit `none` only for an authorized compatibility request;
- complete canonical ordered permission set (normalized name, ordered scopes, and enforcement point — never a digest or lazy lookup);
- exactly one trusted authoring mode: `persona_required` or `unstyled_compat` (asserted by the admitted producer, never copied from an untrusted request field);
- source/workspace authority binding the evidence to the producing invocation.

### `AuthoredOutputRequestV1`

Carries `AuthorshipEvidenceV1` plus:

- `output_kind` (`commit_message`, `pull_request`, `document`, `review_artifact`, or a subsequently versioned kind), source kind, and stable source identity;
- caller's canonical draft and its SHA-256 digest;
- destination/effect class and target identity (preventing cross-repo, cross-branch, cross-PR, or cross-document replay);
- requested voice identity/version when mode is `persona_required`;
- bounded idempotency identity tied to actor, invocation, source, and destination.

`response-composition` accepts version `1` strictly; unknown versions or kinds return a typed denial.

### `AuthoredOutputEnvelopeV1`

Returned immutably by Go `response-composition` on validation + composition:

- actor, effective persona (or explicit `none`), admitted producer, invocation, source, destination, `output_kind`, and complete permission evidence;
- canonical output payload plus source and output SHA-256 digests;
- requested voice identity/version and `voice_outcome` (`applied` | `not_requested` | `fallback_used`);
- content-authorship provenance distinguishing a persona transformation from an unchanged caller draft;
- correlation/idempotency identity and composition decision version.

## Composition and failure semantics

1. Verify admitted producer, evidence version, actor/invocation binding, ordered permission set, authoring mode, source digest, destination binding, persona, and requested voice before producing an envelope.
2. Any mismatch, forged/incomplete evidence, unknown persona/version, disallowed permission state, digest mismatch, cross-target replay, or duplicate idempotency identity with different content denies before application and emits bounded denial evidence.
3. `persona_required` denies when the effective persona or its definition/version is missing — no silent fallback to a default persona or caller-supplied name.
4. `unstyled_compat` preserves the caller's exact draft, records persona `none` and voice `not_requested`, and binds the authenticated actor. An empty or stripped persona field never opts into `unstyled_compat`.
5. Voice transformation runs at most once. If trusted evidence is valid but the optional voice provider is unavailable, times out, or returns invalid/empty output, composition preserves the exact draft with `fallback_used` and records that no persona transformation authored the fallback.
6. Identity/provenance validation and `execution-policy` authorization never fail open.
7. Composition is pure with respect to repositories, forges, documents, and review stores; the effect owner submits the envelope and concrete action/target to `execution-policy` and applies the payload only when allowed and its digest matches the authorized output digest.

## Compatibility and migration

Add the version-1 Go stage in `server-go/modules/response-composition/` alongside the live deduplication stage, then migrate consumers (`git`, `workflows`, `gateway`, review artifacts) one by one. Existing guarded-Git enforcement and the repository ban on AI-attribution trailers remain outer controls. Retained C paths must be strictly byte-preserving bus adapters or parity fixtures with no local persona, voice, permission, or provenance decisions.

## Acceptance criteria

1. Go unit tests in `server-go/modules/response-composition/` and `server-go/modules/delegates/` prove `AuthorshipEvidenceV1` fields (actor, persona/version, ordered permissions, authoring mode, source authority) survive unchanged into `AuthoredOutputEnvelopeV1`.
2. Valid `persona_required` requests apply the selected voice once and return matching source/output digests and persona-transformation provenance for `commit_message`, `pull_request`, `document`, and `review_artifact`.
3. Negative tests prove forged actor/persona, cross-invocation evidence, missing/reordered permissions, unknown persona/version, stripped authoring mode, unauthorized `unstyled_compat`, source/destination mismatch, cross-target replay, and idempotency-key content mismatch each return a typed denial and emit bounded audit evidence.
4. Voice-provider outage, malformed/empty output, timeout, or cancellation after evidence validation yields the exact draft with `fallback_used` and no false persona authorship, without bypassing evidence validation or `execution-policy`.
5. `execution-policy` denial blocks commit, PR, publication, and review persistence even when composition succeeded; an allow applies bytes matching the authorized output digest exactly.
6. Integration tests cover commit messages, PR title/body, documents, and review artifacts through live consumers, and migration evidence enumerates all legacy C callers proving none retain local persona/provenance/policy decisions.
7. Existing guarded-Git and no-AI-attribution checks remain green.

## Non-goals

- `response-composition` does not become a Git, forge, workflow, audit, or authorization engine.
- Does not create a general action-to-persona binding framework or replace `execution-policy`.
