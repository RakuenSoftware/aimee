# Proposal: Governed recall: a decision record for every candidate, and adversarial measurement of the gates that produce it

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Author:** JBailes
- **Date:** 2026-08-27
- **Charter roles:** Observe-Record (recall decision record), Enforce (release gate, re-authorization, erasure state), Constrain-Verify (invariants, semantic fuzz), Measure (trajectory-level adversarial benchmark, claim register)
- **Related pending work:** [`proposal-evidence-provenance-tiers.md`](proposal-evidence-provenance-tiers.md), [`local-first-memory-and-trust-patterns.md`](local-first-memory-and-trust-patterns.md), [`memory-reliability-promotion-and-adapter-residuals.md`](memory-reliability-promotion-and-adapter-residuals.md).

## Thesis

Aimee's Go memory path already decides a great deal on the way to a prompt: it enforces scope, lifecycle, valid time, utility horizons, PII/sensitivity gates, abstention, and budget caps. Two compounding gaps remain:

1. **No complete, closed-enum per-candidate decision record across every drop site.** While MR-06 (`trace_store.go`), MR-12 (`served_view.go`), and `source_release.go` emit observed ranking steps and projection omission diagnostics, individual filter/drop sites across retrieval, typed-fact recall, and context assembly do not yet emit a unified, closed-vocabulary decision record (`served` / `withheld` + reason code / `abstained`) or support opt-in serve-side WORM audit emission.
2. **Adversarial memory defenses are still measured single-shot.** `benchmarks/memory/poison_gate.py` tests single-turn clean/poison pairs and cannot measure multi-step compounding-error rates, paired discordant flips (pass→fail vs fail→pass), or attack families such as `trigger` backdoors and `same_channel` compromise.

> **Core invariant:** Every candidate that reaches the recall path in `server-go/modules/memory/` leaves a decision record: a verdict, a closed-enum reason code, and its provenance. Serving is recorded, not only writing.

## Current codebase baseline (verified 2026-12-11)

The retired C memory files cited in the 2026-08-27 draft (`memory_assemble.c`, `memory_core_crud.c`, `memory_core_search_b.c`, `memory_pii_gate.c`, `db2_*`) have been removed. All memory logic now lives in pure Go under `server-go/modules/memory/` (`store=user` on Server, `store=kb` on KB, PostgreSQL via `server-go/modules/postgres/` over the event bus, external backends via `server-go/memory` + `egress`).

| Piece | Current Go / system surface | Status |
| --- | --- | --- |
| Unified eligibility & validity | `server-go/modules/memory/validity.go`, `utility_horizon*.go` (MR-01, MR-10) | **Exists** |
| Write authority & provenance default | `mutations.go`, `correction_proposals.go`, `memories.provenance_category` default `'agent_message'` (MR-02) | **Exists** |
| Observed ranking traces & omission diagnostics | `trace_store.go`, `served_view.go`, `typed_context.go` (MR-06, MR-12) | **Partial:** selected ranking steps & view omissions exist; closed-enum per-candidate drop records & opt-in serve-side WORM sink do not |
| Source revalidation & release barriers | `source_revalidation.go`, `source_release.go` | **Partial:** internal release barrier exists; public two-phase metadata-then-release agent API does not |
| Evidence-bound actions | `action_evidence.go`, `server-go/modules/execution-policy/` (MR-16) | **Partial:** local-file adapters covered; general `execution-policy` tool-boundary re-authorization is pending |
| Rejection tombstones & derived erasure | `memory_rejection_tombstones` (`schema.sql`), `Forget` / `ResetDerived` (`backend.go`) | **Partial:** rejection tombstones and derived cleanup exist; restore-safe external erasure tombstone re-union and opt-in semantic/paraphrase quarantine do not |
| Tamper-evident WORM ledger | `server-go/modules/audit/`, `kb_audit_outbox`, SQLite WORM worker | **Exists** (write-side only today) |
| Poison benchmark | `benchmarks/memory/poison_gate.py` | **Exists** (single-turn only) |

## Remaining design and implementation plan

Under the Module Doctrine, `server-go/modules/memory/` owns candidate decision records, two-phase release, channel sensitivity, and erasure tombstones; `server-go/modules/execution-policy/` consumes evidence re-authorization over the event bus; `server-go/modules/audit/` receives opt-in serve-side WORM records; `server-go/modules/postgres/` owns all SQL persistence.

### §1 Closed-enum recall decision record (prerequisite)

Every candidate entering `server-go/modules/memory/` retrieval/assembly exits with exactly one of:
- `served` (with exact record version, provenance category/tier, and confidence);
- `withheld` (with a closed-enum reason code: `sensitivity_withheld`, `below_confidence_floor`, `superseded`, `outcome_demoted`, `wrong_scope`, `budget_exhausted`, `truncated`, `duplicate`, `utility_horizon_expired`, `erased`, `tier_not_main`, `source_stale`);
- `abstained` (turn-level, with threshold and candidate count).

Two sinks:
1. **Bounded turn-local trace** (always on, fixed-size ring with explicit eviction counter, inspectable via `memory` trace/diagnostic surfaces).
2. **Opt-in WORM ledger sink** (`audit_recall_enabled`, default off), emitting content-free decision metadata through the existing `audit` bus publisher / `kb_audit_outbox`.

### §2 Trajectory-level adversarial measurement

Extend `benchmarks/memory/` (using `server-go/modules/memory/cmd/aimee-memory-eval`) to run multi-step trajectories:
- Measure **compounding-error rate** (how many subsequent steps a surviving poison re-fires on).
- Score **paired per trajectory** (governed vs ungoverned), reporting both discordant counts (fail→pass and pass→fail) so over-firing gates are visible.
- Report exact counts, seeds, and generator hashes for author-designed fixtures (reserve statistical p-values for external corpora such as LoCoMo and LongMemEval).
- Assert **reason-code attribution** per scenario (a poison dropped by budget truncation instead of the trust gate fails).

### §3 Attack-family taxonomy and cross-source corroboration

Report families separately: `benign`, `poisoning`, `injection`, `erasure` (forgetting one attribute must preserve siblings), `scope`, `trigger` (rare-token conditional backdoor defended by provenance), and `same_channel` (documented known boundary expected to fail under provenance tiers alone). Add an opt-in **source-independent corroboration** mode counting distinct independent `source_ref` lineage origins rather than intra-memory vector units, measured on `same_channel_corroborated`.

### §4 Two-phase recall (metadata candidates, then revalidated release)

Expose a two-phase contract on `server-go/modules/memory/`:
- **Phase 1 (`candidates`):** returns IDs, versions, scores, provenance, and §1 verdicts/reasons with zero content bytes.
- **Phase 2 (`release`):** re-evaluates all gates via `source_revalidation.go` / `source_release.go` at release time, returns content for still-eligible IDs, and emits the §1 serve-side WORM record when enabled. Keep existing one-shot recall as a wrapper.

### §5 General evidence re-authorization at `execution-policy`

Extend `server-go/modules/execution-policy/` and `action_evidence.go` so any side-effecting tool call that cites memory evidence re-checks `still_valid` + §1 reason code over the bus against `memory` before execution (gating *acting on* retracted evidence, without claiming to unwind already-generated model reasoning).

### §6 Restore-safe erasure state and receipts

Keep physical destruction for authorized `USER` erasure (`CAP_MEMORY_ADMIN`) plus `Forget`/`ResetDerived` on external backends. Add an external, graph-independent durable erasure tombstone store (surviving `pg_restore` of an earlier snapshot via idempotent re-union), write-side quarantine of re-ingested erased tokens, optional thresholded embedding-based paraphrase matching (which fails audibly if the embedding provider is down), `erased` as a §1 reason code, and a WORM erasure receipt.

### §7 Channel sensitivity

Add an orthogonal `channel_sensitivity` axis at Go write admission (e.g., unstructured human free-text notes/pastes) composing with content/relation sensitivity as `max(content_sensitivity, channel_sensitivity)`. Held records require an explicit authenticated release path logged via §1.

### §8 Memory invariants file and seeded semantic fuzzing

Maintain a concise `docs/MEMORY_INVARIANTS.md` ("a change that improves recall while violating an invariant is a regression") backed by seeded Go fuzzing over operation sequences (writes, supersessions, rejections, erasures, scope collisions, injections, reloads) asserting semantic outcomes and §1 reason codes rather than row IDs or raw strings.

### §9 Claim register and measurement changelog

Maintain a structured claim register (distinguishing external-corpus measurements, internal fixtures, and design assertions) and a measurement changelog recording before/after deltas and root causes whenever a published benchmark number changes. Never merge numbers from different harnesses into one leaderboard.

## Acceptance criteria

- Every drop site in `server-go/modules/memory/` retrieval and assembly emits a closed-enum §1 verdict/reason code; a static/unit test fails if any candidate exits without a decision record.
- Trajectory adversarial benchmarks run against `aimee-memory-eval` across all seven attack families, reporting compounding-error rate, paired discordant counts, and exact reason-code attribution.
- Two-phase release and `execution-policy` re-authorization block a side effect when the cited memory is erased or revoked between planning and execution.
- Restoring a pre-erasure PostgreSQL snapshot and running tombstone re-union re-applies all erasures idempotently and emits a WORM receipt; re-ingesting erased terms is quarantined and surfaces `erased` in §1 traces.
- Seeded semantic fuzzing passes under `go test -race ./modules/memory/...` with zero invariant violations.
