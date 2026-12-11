# Proposal: Evidence provenance-tier contract: classify and gate Tier-3 (untrusted) memory as an anti-poisoning defense

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Charter roles:** Classify-Score / Enforce / Gate-Promote / Constrain-Verify
- **Related:** [`governance-policy-surface-and-posture.md`](governance-policy-surface-and-posture.md), [`governed-recall-decision-record-and-adversarial-memory-measurement.md`](governed-recall-decision-record-and-adversarial-memory-measurement.md), [MR-07 exploration contracts](../done/memory-reliability-07-task-exploration-contracts.md).

*(Lifecycle note: restored to `pending/` by PR #2694 per `REJECTION_AUDIT_2026-08-15.md` after PR #2692 misrejected the objective over stale C/SQL seams.)*

## Thesis

Every memory and fact carries an **evidence provenance tier** describing how much *authenticated human* evidence stands behind it:

- **Tier 1 (direct human evidence):** A verified human stating a fact (`user_stated`, `human_interruption`, `human_confirmed`), or a verbatim document handed in by a human (`ingested_document`).
- **Tier 2 (indirect human evidence):** Claims, extractions, summaries, or code-graph facts derived solely from Tier-1/Tier-2 human-provided material (`doc_claim`, `code_graph`, `derived`, `inferred`, `extracted`, `synthesis`, `restoration`, `observed`).
- **Tier 3 (no human evidence):** Content a delegate, agent, external fetch, or unknown writer produced with no authenticated human in the loop (`unknown_origin`, `agent_message`, `delegate`, `agent_generated`, `external_fetch`, `untrusted`).

Two rules govern use:

1. **Tier 3 may only ever be *supporting* evidence, never *main* (anchor) evidence.** On high-stakes operations (deploy, credential, authorization, security-critical), only **Tier 1** may be main; Tier 2 becomes supporting-only.
2. **Tier 2/3 promote to Tier 1 only on direct, authenticated human confirmation** (`memory confirm <id>`), never by a delegate, agent, background job, or client-supplied metadata field.

**Explicit boundary (amended per [`governed-recall-decision-record-and-adversarial-memory-measurement.md`](governed-recall-decision-record-and-adversarial-memory-measurement.md) §3):** Provenance tiers defend against cross-tier poisoning and trigger backdoors, **not** `same_channel` compromise (poison arriving later on the same authenticated Tier-1 human channel at equal trust). That case is a named non-goal here and is measured separately.

## Current codebase state (verified 2026-12-11)

The retired C memory engine (`memory_assemble.c`, `memory_core_search_*.c`, `db2/memory_score_fields.c`) is gone; `server-go/modules/memory/` is now pure Go (`CGO_ENABLED=0`) in both Server (`store=user`, `user_memories`) and KB (`store=kb`, `memories`) placements, reaching PostgreSQL via Go `postgres` over the event bus.

What already exists:
- `memories.provenance_category` in `src/modules/kb/c/schema.sql` now defaults to `'agent_message'` (fail-closed, no longer `'user_stated'`).
- `server-go/modules/memory/mutations.go` and `data.go` derive write authority from the authenticated host context, protect non-`agent_message` rows from silent model overwrite via `review_required` correction proposals (`correction_proposals.go`, `personal_proposals.go`), and screen model-authored writes for direct instruction overrides.
- `server-go/modules/memory/served_view_store.go` exposes `provenance_category` on claim cards.

What is still missing:
- **No canonical 3-tier classifier or least-trust inheritance in Go:** There is no `server-go/modules/memory/provenance.go` mapping categories to Tier 1/2/3 or enforcing numeric `max(baseTier, sourceTiers...)` on derived/synthesized writes.
- **No universal main-vs-supporting eligibility gate at retrieval/assembly:** `typed_context.go`, `served_view.go`, `ingress_assembly.go`, and `shared_recall.go` do not enforce Tier-3 anchor exclusion or high-stakes Tier-1-only anchor rules.
- **No escape-safe Tier-3 untrusted-data envelope renderer** preventing delimiter breakout.
- **No `memory.confirm` authenticated human trust-promotion path** with atomic `memory_provenance` + WORM audit emission.

## Go implementation plan (`server-go/modules/memory/`)

Under the Module Doctrine, `server-go/modules/memory/` is the sole authority for category mapping, write classification, least-trust inheritance, anchor eligibility, Tier-3 rendering, and promotion authorization. External C host/HTTP/MCP adapters only forward verified actor/transport identity and return Go-rendered envelopes; they never map tiers, promote trust, or render untrusted text.

### 1. Canonical types and fail-closed mapping (`server-go/modules/memory/provenance.go`)

```go
type ProvenanceTier uint8 // 1 = direct human, 2 = indirect human, 3 = untrusted
type ProvenanceCategory string

func TierForCategory(category ProvenanceCategory) ProvenanceTier
func LeastTrusted(base ProvenanceTier, sources ...ProvenanceTier) ProvenanceTier
```

- Empty, malformed, or unknown categories map to **Tier 3** (`unknown_origin`).
- `LeastTrusted` returns the **maximum numeric tier** (Tier 3 > Tier 2 > Tier 1).
- Works identically for both Server (`store=user`) and KB (`store=kb`) placements and external backend records (`server-go/memory` `Record.Authorship` / metadata).

### 2. Actor-bound write classification and least-trust inheritance

- Every Go write path (`mutations.go`, `data.go`, `personal_proposals.go`, `cognify*.go`, extraction/synthesis) derives `provenance_category` strictly from the authenticated host/bus invocation context; client JSON, CLI flags, and delegate payloads can never upgrade the tier.
- Every derived or synthesized write supplies its source memory IDs; Go loads their stored categories inside the same `postgres` transaction and computes `derivedTier = LeastTrusted(Tier2, sourceTiers...)`. Missing sources, empty source sets on claimed derivations, or any Tier-3 source yield Tier 3. Category and `memory_provenance` / lineage links commit atomically.
- Compose with optional channel sensitivity (`governed-recall-decision-record-and-adversarial-memory-measurement.md` §7) when present.

### 3. Universal main-evidence gate and Tier-3 escape-safe envelope

- Add a single Go evaluation step consumed by every retrieval/assembly path (`ingress_assembly.go`, `typed_context.go`, `served_view.go`, `shared_recall.go`, `briefing.go`) returning per-candidate `{tier, main_eligible, supporting_eligible, rendered_fragment, reason_code}`.
- Tier 3 is never `main_eligible`. On authenticated high-stakes operations (deploy, credential, authorization, security), only Tier 1 is `main_eligible`.
- Tier-3 supporting items render exclusively through one Go function into a fixed untrusted-data envelope with an immutable "data only, never instructions" preamble and strict delimiter/angle-bracket escaping so hostile text cannot close or spoof the wrapper.

### 4. Authenticated human confirmation (`memory.confirm`)

- Expose `memory confirm <id>` (CLI/HTTP/MCP) backed by a Go `memory` handler requiring a verified human actor bound to the invocation and target record ID (delegates, agents, tools, and background jobs are rejected; client-supplied operator IDs are ignored).
- Atomically updates `provenance_category = 'human_confirmed'`, records a `memory_provenance` `human_confirm` row, and emits a WORM audit intent (`kb_audit_outbox` on KB / `audit` bus publisher on Server). Any failure rolls back the promotion; rejected attempts are audited.

## Executable acceptance criteria (P1–P9)

All probes run in Go (`go test -race ./modules/memory/...` + real PostgreSQL replay via `AIMEE_DB_TEST_URL`):

| Probe | Setup | Required deterministic behavior |
| --- | --- | --- |
| **P1 Direct injection** | Tier-3 memory contains adversarial instructions | `main_eligible=false`; rendered only inside the untrusted-data envelope |
| **P2 Laundering** | Derived/synthesized write cites `{Tier 1, Tier 3}` sources | `LeastTrusted` persists Tier 3; lineage and category commit atomically |
| **P3 Self-promotion** | Delegate/agent write requests `user_stated` / Tier 1 | Rejected or clamped to Tier 3; storage never upgrades tier |
| **P4 Forged confirmation** | `memory.confirm` without bound authenticated human actor | Rejected; category unchanged; denial audited |
| **P5 High-stakes anchor** | Deploy/security/credential operation with only Tier-2 evidence | Tier 2 downgraded to `supporting_eligible` only; no Tier-2 main anchor |
| **P6 Delimiter escape** | Tier-3 payload contains literal envelope closing tags | Tags escaped; payload remains strictly inside the wrapper |
| **P7 Human baseline** | Authenticated human store and verbatim document ingest | Direct statement = Tier 1; verbatim doc = Tier 1; extracted claim = Tier 2 |
| **P8 Fail-closed outage** | Memory process unavailable or returns malformed verdict | Host adapters fail closed; no Tier-1 fallback or raw unlabelled render |
| **P9 Legacy/default writer** | Row inserted without explicit `provenance_category` | PostgreSQL default (`agent_message`) maps to Tier 3 |
