# Proposal: One governance policy surface — posture profiles, gate completion, and oversight controls

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Origin:** Governance arc Part 2 (commissioned 2026-07-13; refreshed 2026-12-11 for shipped defaults and Go-module ownership).
- **Arc companions:** [`governance-attestable-enforcement.md`](governance-attestable-enforcement.md) (Part 1), [`governance-agent-identity-and-artifact-trust.md`](governance-agent-identity-and-artifact-trust.md) (Part 3).
- **Builds on:** [`governance-decision-records-and-action-audit.md`](../done/governance-decision-records-and-action-audit.md), `docs/ORG_GOVERNANCE.md`.
- **Charter roles:** Enforce / Gate-Promote / Classify-Score.

## Current codebase baseline (what already shipped)

Several hazards from the 2026-07-13 draft have already been fixed in the current checkout:

- **`wfe_live_forge_enabled` is now default-OFF** (`docs/gen/configuration.md`, `src/headers/wfe_live_forge.h:4`, `src/server/wfe_live_delegate.c:547`). Live forge requires explicit operator opt-in and re-checks the merge-target rail on every operation.
- **Centralized integrity ingress (`src/integrity_ingress.c`) is wired** across learning (`src/modules/learning/learning_router.c`), KB PDF and document ingest (`src/kb/ingest/kb_doc_pdf.c`, `src/kb/ingest/kb_ingest_workers.c`), memory recall (`src/modules/kb_client/kb_client_memory.c`, `src/server/server_memory.c`), and ingress preinjection (`src/server/ingress_preinject.c`).
- **Proposal-trigger kill switch exists** (`test_scan_proposals_honors_autonomy_kill_switch` in `src/tests/test_trigger.c`).
- **Org-level budgets, rate limits, and spend reporting exist on KB** (`docs/ORG_GOVERNANCE.md`: `aimee-kb budget set/show`, `aimee-kb rate set/show`, `aimee-kb spend`).

## Remaining gaps

Operators still configure individual defensive flags piecemeal rather than through one auditable posture surface, and key runtime oversight controls remain incomplete:

1. **No unified posture profile (`governance.profile`) (B1).** There is no single `observe | standard | hardened` defaults layer expanding to a pinned, golden-tested table of flags and feeding Part 1's `policy_rev` / `policy.snapshot`.
2. **Integrity-gate coverage and staging remain incomplete on remaining ingresses (B2).** Watch-dir trigger materialization (with QUARANTINE → forced `interactive` mode), webchat inbound attachments/pastes, and Server personal memory writes (`server-go/modules/memory`) need consistent `integrity_ingress_decide` / Go policy staging with a fenced-code/quotation carve-out for documentation/proposals.
3. **No first-class `require_approval` action verdict wired end-to-end (B3).** Go `execution-policy` (`docs/modules/execution-policy.md`, principal `17`, event `8449`) supports typed `allow | deny | approval` verdicts in its contract, but legacy `pre_tool_check` callers and workflow/hook paths do not uniformly route `approval_required` into `aimee-wfe` human-gate parking or synchronous hook retry guidance.
4. **No fleet-wide operator autonomy kill switch or server-side rolling spend gate (B4).** There is no single `aimee autonomy stop / resume` command that parks all running autonomous workflows, disarms triggers, revokes active delegate job leases, and writes a chained `autonomy.stop` WORM row; nor a Server-side rolling spend ledger that transitions to `require_approval` / park across runs (complementing KB org budgets).

## Module Doctrine ownership

- **Go `governance`** (`server-go/modules/governance`) and **Go `config`** (`server-go/modules/config`) own the `governance.profile` expansion table, override resolution, and `policy_rev` / `policy.snapshot` emission.
- **Go `execution-policy`** (`server-go/modules/execution-policy`, principal `17`, event `8449`) owns `allow | deny | require_approval` action verdicts, blast-radius enforcement thresholds, and externalization gating.
- **Go `workflows` (`aimee-wfe`)** owns parking `approval_required` work items behind `gate.human` and enforcing `autonomy stop / resume` across active runs.
- **C resource plane and hooks** (`src/server/`, `src/cli/cmd_hooks.c`) mechanically apply the Go verdict and surface synchronous approval instructions without owning policy decisions.

## Remaining deliverables

### B1: Governance profiles (`observe | standard | hardened`)

Add `governance.profile` as a defaults layer (explicit per-flag overrides always win) expanding to a pinned, golden-tested table:

| Control | `observe` (default) | `standard` | `hardened` |
| --- | --- | --- | --- |
| `audit_worm_enabled` | on (dual-write) | on (authoritative) | on (authoritative, fail-closed) |
| Integrity ingress mode | on / shadow | on / enforce block-severity non-user content | on / enforce |
| Trigger `mode` default | interactive (or explicit rule) | interactive unless workflow declares pre-externalization gate | interactive |
| `wfe_live_forge_enabled` | off (explicit opt-in) | off (rail-bounded when enabled) | off (every forge op behind `gate.human` when enabled) |
| Blast-radius check | advisory | advisory | enforce (block over threshold; `require_approval`) |
| Native-gate stage | advisory | soft | hard |
| Remote bearer rate limit | configurable | non-zero default | strict non-zero default |

Profile + effective flags hash to Part 1's `policy_rev` and emit a `policy.snapshot` WORM row on load/reload.

### B2: Integrity-gate completion

- Wire watch-dir trigger materialization so `REJECT` parks the item with verdict metadata and `QUARANTINE` forces `mode: interactive`.
- Screen Server/KB memory writes at the Go `memory` mutation boundary (complementing [`proposal-evidence-provenance-tiers.md`](proposal-evidence-provenance-tiers.md)) and webchat inbound attachments (`web` source class).
- Add an allowlisted fenced-code/quotation carve-out before enforcing on documentation/proposal watch-dirs, and emit `ingest.integrity` WORM rows for every verdict.

### B3: First-class `require_approval` verdict

- Wire Go `execution-policy`'s `approval_required` verdict across all delegate, workflow, and hook callers.
- **Workflow/delegate paths:** park in `aimee-wfe` (`pending_human`), resume only upon a verified human approval decision (`gate.approve` WORM row).
- **Interactive primary hooks:** return structured deny-with-instruction JSON referencing the pending approval item in `runtime-web`; retry succeeds once approved.

### B4: Operator autonomy kill switch and rolling spend ceiling

- Add `aimee autonomy stop [--scope trigger|run|all]` and `aimee autonomy resume`: atomically disarms trigger rules, parks active autonomous `aimee-wfe` runs at the next step boundary, revokes active delegate job leases, and writes an `autonomy.stop` / `autonomy.resume` WORM row.
- Add a rolling Server-side spend check (summing existing cost-accounting rows per principal/scope/day) with a soft ceiling → `require_approval` (B3) and a hard ceiling → park.

## Non-goals

- Replacing KB org-level team/project budgets and rate limits (`docs/ORG_GOVERNANCE.md`).
- Introducing an external policy DSL (OPA/Cedar).
- Policing unmediated direct-LLM clients (visibility belongs to Part 3's fleet registry).

## Acceptance criteria

- **B1:** Golden tests verify `observe | standard | hardened` expansion; explicit overrides win; profile changes rotate `policy_rev` and emit `policy.snapshot`.
- **B2:** Seeded hostile `.md` in a watch-dir triggers `QUARANTINE` → interactive park + `ingest.integrity` row; identical text from `user_stated` chat passes; fenced-code carve-out passes quoted patterns.
- **B3:** Matching rule under `standard` returns `approval_required`, parks workflow/delegate execution, resumes only on verified human approval, rejects forged approval tokens, and returns retry instructions on synchronous hooks.
- **B4:** `aimee autonomy stop` parks running autonomous items, disarms triggers, revokes leases, and writes `autonomy.stop`; crossing soft/hard spend ceilings triggers `require_approval` and park respectively.
