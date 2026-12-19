# Proposal: Verification last-mile net assessment

- **State:** pending
- **Date:** 2026-08-28
- **Updated for current system:** 2026-12-11
- **Owners:** workflow/lifecycle (`server-go/modules/workflows`, `server-go/aimee`), learning/eval (`server-go/modules/learning`, `server-go/modules/benchmarks`), KB ingress (`src/kb/http/kb_http_ingest.c`), and skills (`server-go/modules/skills`) maintainers
- **Related:**
  [`aimee-dev-lifecycle-workflow.md`](../done/aimee-dev-lifecycle-workflow.md),
  [`recursive-self-improvement-closing-the-loops.md`](../done/recursive-self-improvement-closing-the-loops.md),
  [`local-first-memory-and-trust-patterns.md`](local-first-memory-and-trust-patterns.md),
  [`structured-pdf-ingestion-and-evidence-layer.md`](../done/structured-pdf-ingestion-and-evidence-layer.md),
  [`evidence-lifecycle-p3-document-lifecycle-contract.md`](../done/evidence-lifecycle-p3-document-lifecycle-contract.md),
  [`current-stack-roi-experiment-suite.md`](current-stack-roi-experiment-suite.md), and
  [`skills` module](../../modules/skills.md)

## Decision

Adopt four narrow, owner-scoped verification improvements inside systems Aimee already owns — without adding signed execution receipts, a second WORM/audit store, a second verdict bus, a parallel memory layer, or fleet-wide policy coordination:

1. **P0 — Blocker-set convergence:** Measure review progress by normalized, ID-independent blocking-finding fingerprints rather than only byte-identical artifact and feedback hashes.
2. **P0 — Relevant admitted regressions:** Deterministically select and run relevant `admitted` regression tasks during workflow verification through the existing candidate ledger and eval runner.
3. **P1 — Structural document-channel inspection:** Statically inspect rich-document packages/DOMs for concealed channels, active content, and resource bombs before conversion or KB persistence.
4. **P2 (conditional) — Executable held-out skill trials:** Gate production skill-promotion wiring behind a bounded paired A/B pilot proving executable held-out trials catch materially more defects than stored-response fixtures at acceptable cost.

```mermaid
flowchart TB
    subgraph WORKFLOW[Existing workflow and PostgreSQL lifecycle]
        RF[review feedback] --> BS[normalized blocker set]
        BS --> CR[compare prior round]
        CR --> LP[existing loop or park transition]

        CP[changed paths] --> RS[relevant admitted-regression selector]
        EL[(existing eval-candidate ledger)] --> RS
        RS --> MF[revision-bound selection manifest]
        MF --> OE[observe evidence or enforce<br/>through existing eval runner]
    end

    subgraph KB[Existing KB ingress and PostgreSQL document store]
        DOC[raw rich-document bytes] --> INS[bounded structural inspection]
        INS -->|clean| NORM[existing normalizer and ingest]
        INS -->|non-clean| STOP[stop before persistence]
        NORM --> PG[(existing KB PostgreSQL document lifecycle)]
    end

    subgraph SKILLS[Existing skills owner]
        SK[resolved skill + held-out cases] --> AB[paired baseline / treatment trials]
        AB --> REP[digest- and budget-bound report]
        REP --> OP[operator review<br/>no automatic promotion]
    end
```

## Current implementation status (bounded code landed; activation evidence pending)

All four bounded implementations are present in the codebase and stop at their designed activation gates:

1. **Blocker-set convergence (`server-go/modules/aimee/families/lifecycle_transitions.go`):** Review feedback carries deterministic, ID-independent blocker fingerprints into the existing convergence row. `observe` records strict subset, equality, growth, and churn without changing routing; `enforce` counts only strict shrinkage as progress and falls back to exact-hash convergence with `blocker_set_unavailable` when structured blockers are absent.
2. **Relevant admitted regressions (`server-go/modules/workflows` & `learning`):** Workflow verification deterministically selects `admitted` regression tasks by explicit provenance path, origin reference, or exact path token, emitting a revision- and diff-bound manifest. `observe` mode is configured in standard change workflows; `enforce` runs only ledger-identical admitted task bytes and fails closed on truncated candidate scans (code-graph expansion remains explicitly marked unavailable).
3. **Structural document-channel inspection (`src/kb/http/kb_http_ingest.c`, `docs/KNOWLEDGE.md`):** KB HTTP ingestion runs an in-process, resource-bounded HTML and OOXML structural inspector before conversion or staged writes, detecting hidden channels, active content, external relationships, malformed packages, nested archives, and decompression limits, then passing concealed text through the existing lexical poison gate. `AIMEE_KB_DOCUMENT_INSPECTION` remains **off by default** while rollout evidence is collected.
4. **Executable held-out skill trials (`src/server/server_skill.c`, `aimee skill eval-exec`):** `aimee skill eval-fixtures` preserves stored-response compatibility, while `aimee skill eval-exec` runs bounded paired baseline/treatment trials against operator-held cases in `.aimee/skill-evals/<name>` with balanced order, frozen routes, hard call/output/spend caps, deterministic graders, and content-addressed manifests. No result changes production promotion state.

## Remaining activation evidence required to close

This proposal stays `pending` because shipping code behind `observe`/default-off flags is not activation evidence. Closing each slice independently requires:

1. **Slice 1 (blocker-set convergence):** Shadow calibration comparing normalized blocker-set classification against legacy hash convergence on real review rounds, verifying producer stability (no model-in-the-loop equivalence) before enabling `enforce` by default.
2. **Slice 2 (admitted regressions):** Shadow run-all vs selected comparison on a preregistered sample reporting selection rate, missed failures, flake rate, wall time, and realized provider cost; optionally wiring code-graph reachability once provenance coverage is verified.
3. **Slice 3 (structural document inspection):** Explicitly enabled rollout evidence for `AIMEE_KB_DOCUMENT_INSPECTION` on OOXML/HTML (false-positive rate on legitimate documents with comments/notes/alt-text vs adversarial catch rate), plus coordinate-aware PDF hidden-channel integration before enabling by default.
4. **Slice 4 (executable skill trials):** Bounded pilot report on known-good, known-bad, overfit, and no-effect skills across at least two supported model/route conditions, ending with an explicit **fund promotion wiring** or **stop and retain fixture linting** decision.

## Ownership and Module Doctrine alignment

- **Workflow convergence & regression selection:** Go-owned in `server-go/modules/workflows`, `server-go/aimee`, and `server-go/modules/learning`, persisting solely through `server-go/modules/postgres`.
- **KB structural inspection:** Enforced at KB ingress (`src/kb/http/kb_http_ingest.c`) before any document staging or PostgreSQL write; sensitivity and quarantine remain owned by the existing KB document lifecycle.
- **Executable skill trials:** Owned by `skills` (`server-go/modules/skills`) and `benchmarks`, executing in isolated worktrees/sandboxes with deny-by-default tools and full cost attribution.
- **Audit & WORM:** Every slice emits through existing lifecycle and WORM audit paths; no duplicate audit store or signed-receipt protocol is introduced.

## Acceptance criteria

```yaml acceptance
- id: 1
  tier: mechanical
  check: "python3 scripts/check-proposal-links.py"
- id: 2
  tier: mechanical
  check: "python3 scripts/check-proposal-reconcile.py"
- id: 3
  tier: mechanical
  check: "python3 scripts/check-docs.py"
```

Slice closure additionally requires:

- **Slice 1:** Shadow calibration report + explicit decision to enable `enforce` (or stop and keep round caps).
- **Slice 2:** Shadow selected-vs-run-all report demonstrating acceptable missed-fault and cost bounds before enabling blocking mode.
- **Slice 3:** Enabled rollout evidence for `AIMEE_KB_DOCUMENT_INSPECTION` (OOXML/HTML) and PDF hidden-channel integration before changing the default flag.
- **Slice 4:** Pilot report with explicit ship/stop funding verdict; no silent promotion integration.

## Non-goals

- Adding signed execution receipts, a second WORM/audit ledger, a second verdict bus, or fleet-wide policy coordination.
- Proving logged observations are factually true or treating model text as a cryptographic trust root.
- Executing every admitted regression on every change, or claiming ROI before measured activation and realized-cost evidence exist.
