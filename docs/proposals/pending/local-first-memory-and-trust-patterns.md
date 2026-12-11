# Proposal: Local-first memory & trust patterns: concepts to adopt

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Author:** JBailes
- **Date:** 2026-07-09
- **Charter roles:** Persist (memory synthesis, quarantine, compaction), Review (out-of-band approval gates, provenance, undo), Execute (idempotent side effects), Reason (trust-tier gating).

## Threat model and scope

These transferable patterns target three failure modes when an autonomous agent consumes content it did not author:

1. **Indirect prompt injection (IPI):** instructions smuggled through tool output, retrieved memory, or inbound channel messages.
2. **Unattended memory drift:** self-authored agent notes silently becoming authoritative facts.
3. **Duplicated or unauthorized side effects:** retried or mis-scoped calls sending a message twice, opening duplicate PRs, or escalating capabilities.

"Owner" always means an **authenticated principal on a trusted transport**, never an in-process boolean or model-controlled field. Prompt-level labelling is defense-in-depth only, never an enforcement boundary.

## Current codebase status (verified 2026-12-11)

The 2026-07-09 draft listed `[verify]` placeholders against retired C files (`memory_lifecycle.c`, `context_reduce.c`, `memory_pii_gate.c`, `memory_fact_gate.c`, `cmd_agent_delegate.c`, `db1_agent_job_take_lease`). Under the current Go module architecture:

| Pattern | Current codebase reality | Remaining work here vs. sibling proposals |
| --- | --- | --- |
| **1. Event-triggered self-synthesis → quarantine + undo** | `server-go/modules/memory/` owns `correction_proposals.go` (protected edits) and `hygiene_run.go` (MR-14 proposal-only hygiene); `server-go/modules/economizer/` owns context compaction | **Pending here** (coordinates with [`memory-auto-population-phase4.md`](memory-auto-population-phase4.md)): proactive lifecycle-event synthesis into a self-synthesized quarantine tier with snapshot-at-write undo and derived-artifact linkage |
| **2. Compressed-in-context / verbatim-on-demand split + codec** | `server-go/modules/memory/context_assembly.go` and `economizer` own byte-bounded context assembly | **Pending here** (small-model/constrained tiers only): linked compressed/verbatim record pairs with a versioned, whole-token deterministic shorthand codec |
| **3. Owner-gated passive injection + soft provenance labelling** | Server (`store=user`) and KB (`store=kb`) are physically isolated; `compose-recall` never leaks personal rows to KB; `mutations.go` screens direct instruction overrides | **Partially tracked in [`proposal-evidence-provenance-tiers.md`](proposal-evidence-provenance-tiers.md).** Remaining here: cross-cutting audit of every passive-injection site in Go `aimee`/`memory`/`response-composition` to enforce structural owner-gating on non-owner sessions |
| **4. Unified trust-tier tool policy for non-owner sessions** | `server-go/modules/execution-policy/` and `server-go/modules/delegates/` exist; tracked in [`capability-scoped-agent-execution.md`](capability-scoped-agent-execution.md) | **Delegated to `capability-scoped-agent-execution.md`** (default-deny, fail-closed, auth-derived owner, structural tool absence, out-of-band step-up; PIN-in-chat explicitly rejected) |
| **5. Out-of-band human gate + write-time redacted audit for all self-authored artifacts** | Autonomous-dev `git_verify` + worktree isolation exist for code; `server-go/modules/audit/` owns WORM audit | **Pending here:** extend out-of-band human approval (unreachable as an agent tool) and append-time redacted, retention-bounded audit to *non-code* self-authored artifacts (skills, prompt templates, personas) |
| **6. Canonicalized two-phase idempotency ledger for outbound side effects** | `aimee-wfe` steps and delegate leases guard *concurrent* execution; MR-16 (`action_evidence.go`) covers local-file evidence binding | **Pending here** (coordinates with [`memory-reliability-promotion-and-adapter-residuals.md`](memory-reliability-promotion-and-adapter-residuals.md) item 5): sequential-retry two-phase (`in_flight` → `done`) idempotency ledger keyed on canonicalized semantic intent for outbound-action tools |
| **7. Curator-side skill-capture trigger** | `server-go/modules/skills/` and `server-go/modules/learning/` exist | **Pending here:** curator-side tool-call-count trigger queuing a skill-capture candidate for owner review (never injected as an untrusted prompt nudge) |

## Remaining design (Module Doctrine aligned)

All policy and state live in Go modules communicating exclusively over the event bus (`memory`, `execution-policy`, `skills`, `learning`, `economizer`, `audit`, `postgres`); C retains only transport and host edge adapters.

1. **Event-triggered self-synthesis quarantine + undo (`memory` + `economizer`):** Trigger on explicit lifecycle events (session/turn close, turn-count threshold, delegate completion — never wall-clock idle). Tag rows `self-synthesized` so no automated curator stage may promote them to identity/hard tiers. Snapshot the prior rolling summary at each write (safe for non-deterministic LLMs) so single-item undo restores the prior snapshot and flags linked derived artifacts.
2. **Passive-injection owner-gate audit (`memory` + `aimee` + `response-composition`):** Enumerate every prompt-assembly site that injects personal memory, project lists, or bios; enforce a structural authenticated-owner check so non-owner sessions never receive passive personal injections. Layer inline data-not-instructions labelling underneath as defense-in-depth only.
3. **Out-of-band approval + write-time redacted audit for non-code artifacts (`skills` + `governance` + `audit`):** Syntax checks (`compile`/parse) are correctness filters only; approval for agent-authored skills, templates, and personas is deliberately not an agent-callable tool. Redact tokens, keys, passwords, and PII at append time before persisting audit entries, failing closed (`redaction_uncertain`, raw span withheld) on detector error, with bounded size/time rotation.
4. **Canonicalized two-phase idempotency ledger (`execution-policy` + `tools` + `postgres`):** Strip non-semantic fields (timestamps, nonces, trace IDs) before hashing semantic call intent; record `in_flight(request_id)` before executing outbound-action tools and transition to `done(result)` on success (never caching failures as success). Composes with existing delegate leases.
5. **Curator-side skill-capture trigger (`skills` + `learning`):** Emit a one-time curator signal when an owner-authorized multi-step run crosses a configurable tool-call threshold, queuing a reviewable skill candidate without mutating untrusted session prompts.
6. **Compressed/verbatim split + versioned shorthand codec (`memory` + `economizer`, constrained-model tiers only):** Store linked compressed/verbatim pairs with a persisted codec version and whole-token longest-match map so the verbatim copy remains authoritative and on-demand recallable.

## Prioritization

1. **Passive-injection owner-gate audit** (High value, Medium effort; prerequisite for non-owner hardening).
2. **Two-phase canonicalized idempotency ledger** (High value, Low–Medium effort; protects outbound side effects).
3. **Event-triggered self-synthesis quarantine + undo** (High value, Medium effort; coordinates with `memory-auto-population-phase4.md`).
4. **Out-of-band approval + write-time redacted audit for non-code artifacts** (Medium–High value, Low–Medium effort).
5. **Curator-side skill-capture signal** (Medium value, Low effort).
6. **Compressed/verbatim split + codec** (Medium value, constrained small-model tiers only).

## Acceptance criteria

- Passive-injection audit test suite verifies that non-owner sessions receive zero personal memory/bio/project injections across all prompt-assembly sites.
- Two-phase idempotency tests prove that a retried outbound tool call with changed trace ID/timestamp deduplicates to one execution, an `in_flight` crash does not silently double-send, and a failed call is not cached as success.
- Self-synthesized quarantine tests prove automated stages cannot promote `self-synthesized` rows to authoritative tiers and single-item undo restores the prior snapshot and flags derived links.
- Non-code artifact approval cannot be invoked from any agent tool surface, and write-time redaction strips planted secrets/PII before disk persistence (failing closed on detector error).
- Skill-capture trigger queues a review candidate on threshold crossing without injecting prompts into non-owner sessions.
