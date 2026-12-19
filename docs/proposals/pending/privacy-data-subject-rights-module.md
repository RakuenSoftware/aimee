# Proposal: `privacy` Go module — data-subject rights over everything Aimee persists

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Author:** JBailes (original 2026-08-27; refreshed 2026-12-11 for Go-module + PostgreSQL architecture and shipped erasure intents)
- **Proposed module id:** `privacy` (`server-go/modules/privacy`, optional, `enabled_by_default: false`, `runtime_toggle.supported: false`)
- **Charter roles:** Classify-Score (subject-data registry), Plan (dry-run report), Enforce (erasure, restriction, requester authority), Attest (signed receipts), Constrain-Verify (coverage latch, residual verification).
- **Depends on:** [`governed-recall-decision-record-and-adversarial-memory-measurement.md`](governed-recall-decision-record-and-adversarial-memory-measurement.md) (for recall decision records / Art. 18 restriction and KB-wide tombstones).
- **Related:** [`proposal-evidence-provenance-tiers.md`](proposal-evidence-provenance-tiers.md), `docs/DATA_GOVERNANCE.md`.

## Thesis

The request workflow (`plan`, `approve`, `execute`, `verify`) is straightforward; the hard problem is **knowing every persisted store that holds data about a person and where derived copies live** — and preventing silent drift as schemas grow. A hand-written table list is wrong the day the next migration lands.

The load-bearing control is a **declared, CI-enforced subject-data disposition for every persisted store, defaulting fail-closed** across Server PostgreSQL (`server-go/modules/aimee/families/`), KB PostgreSQL (`src/modules/kb/c/schema.sql`), pgvector tables, and on-disk artifact classes — mirroring the existing `rel_types.sensitivity NOT NULL DEFAULT 'pii'` and `ownership_complete: true` latches.

## Current codebase baseline (what already shipped)

Since the 2026-08-27 draft, an important erasure foundation has already shipped on Server and KB:

- **Durable personal-memory erasure intents and restore guards (`server-go/modules/aimee/families/`):**
  - Migration 23 (`schema_subject_erasure.sql`): idempotency journal `db1_subject_erasure_request`.
  - Migration 36 (`schema_personal_memory_erasure.sql`): `user_memory_erasure_epoch`, `user_memory_erasure_intents`, `user_memory_erasure_sessions`, and the `user_memory_erasure_restore_guard` trigger that blocks re-inserting or restoring erased personal memory payloads/sessions.
  - Migration 37 (`schema_subject_erasure_receipts.sql`): `memory-erasure-v2` session-digest receipt columns and `user_memory_prepare_subject_erasure()`.
  - `server-go/modules/aimee/families/sessions.go` (`serverSessionEraseSubject`, `serverSessionErasureReceipt`), `schema.go` (`ReplayErasureIntents`), and live PostgreSQL tests in `subject_erasure_live_test.go`.
- **Cross-store PostgreSQL erasure verification:** `subject-erasure-pg-test.sql` exercises retryable erasure across Server/KB stores with minimized WORM outbox evidence.
- **Core primitives:** Go `memory` (`server-go/modules/memory/`), Go `postgres` (`server-go/modules/postgres/`), Go `execution-policy` (`server-go/modules/execution-policy/`, principal `17`), `audit` WORM (`src/modules/audit/`), `vault` signing custody (`src/modules/vault/`), and `workspace` containment (`server-go/modules/workspace/`, `src/modules/workspace/`).

## Remaining gaps

1. **No `privacy` Go module** (`server-go/modules/privacy/` does not exist).
2. **No CI-enforced subject-data registry (`check-subject-data-coverage`).** New tables in Server migrations (`server-go/modules/aimee/families/*.sql`) or KB migrations (`src/modules/kb/c/schema.sql`) can land unclassified without failing CI.
3. **No reviewable subject resolution or read-only `plan` surface.** There is no non-destructive dry-run report enumerating matched rows, match basis/confidence, joint records, derived material, and unenumerable stores.
4. **No unified `approve` / `execute` / `verify` lifecycle, signed Vault receipts, or `aimee privacy` / `/v1/privacy/*` surface.**
5. **No portability export bundle (Art. 20), joint-record handling, or recall-time restriction (Art. 18).**

## Module Doctrine design

### 1. Ownership and boundaries

- **Go `privacy`** (`server-go/modules/privacy`, optional, `enabled_by_default: false`, `runtime_toggle.supported: false`) owns: the subject-data registry and coverage latch, subject resolution, rights operations (access, portability, erasure, restriction, rectification), request lifecycle, and signed receipt generation.
- **Does not own:** the audit ledger (`audit`), action authorization (`execution-policy`), signing material (`vault`), organizational identity (`governance`, optional consumer — NOT a hard dependency so single-operator deployments still get privacy rights), PostgreSQL connections (`postgres`), memory semantics (`memory`), or external ITSM/ticketing intake connectors.
- **C `/v1` HTTP boundary** exposes `/v1/privacy/*` and routes requests over the event bus to `server-go/modules/privacy`; `aimee privacy <map|subject|plan|approve|execute|verify|receipt>` calls those routes.

### 2. Subject-data registry and CI coverage latch

Every persisted store (each Server migration table, each KB schema table, each pgvector table, each on-disk artifact class) carries one declared disposition:

| Disposition | Meaning | Required fields |
| --- | --- | --- |
| `subject_data` | Holds data about a person directly | subject-key path + joint-record flag |
| `derived` | Computed from another store | parent store + cascade/tombstone reachability claim |
| `no_subject_data` | Structural, operational, or code-only | one-line justification |
| `evidence_retained` | Deliberately not erased (WORM audit / erasure receipts) | retention rationale + non-content invariant |

- **Fail closed:** An unclassified store is treated as `subject_data` with unknown key path, forcing any overlapping request to report `partial` / incomplete rather than silent success.
- **CI latch (`check-subject-data-coverage`):** Parses all `CREATE TABLE` definitions in `server-go/modules/aimee/families/*.sql` and `src/modules/kb/c/schema.sql` and fails CI if any table lacks a registry entry.

### 3. Subject resolution and joint records

- Resolution is a reviewable `plan`-time step showing exact-key vs heuristic match basis and confidence per store.
- Stores marked as holding joint records (data mentioning multiple people) are flagged in the plan. Under erasure, joint records default to redacting the subject's portion (or explicit operator disposition) rather than silently destroying another user's record; under export, third-party data is withheld/redacted rather than disclosed.

### 4. Request lifecycle (`plan` → `approve`/`reject` → `execute` → `verify`)

- **`plan` (read-only):** Opens no write transaction; produces a deterministic hashed plan listing matched rows, match basis, joint records, derived fan-out, and any unenumerable stores. Safe to expose as a read-only tool.
- **`approve` / `reject`:** Records human identity (from verified transport/governance principal, never self-reported payload) against the exact plan hash; stale plans (mutated data since plan generation) are refused.
- **`execute` (idempotent per request ID):** Gated by `server-go/modules/execution-policy`; NOT exposed as an agent-callable tool by default. Composes existing physical deletion + durable erasure intents/tombstones (`user_memory_erasure_intents`, `db1_subject_erasure_request`, KB equivalent) + Vault-signed non-content receipt appended to WORM.
- **`verify` (evidence, not ack):** Re-enumerates every registered store after execution and reports exact residual counts/locations (zero residuals vs explicit residual list).

### 5. WORM audit compatibility and honest limits

- WORM audit ledgers are classified `evidence_retained` and never row-deleted; structurally, they must contain only non-content identifiers, digests, counts, and verdicts (pinned by automated content-leak tests).
- Receipts explicitly state what Aimee confirmed erased and what is outside Aimee's boundary (already-transmitted upstream model prompts, external replicas/backups not yet replayed through `ReplayErasureIntents`).
- Art. 18 restriction is implemented as a recall-time exclusion reason in Go `memory` rather than destructive erasure.

## Phasing

| Phase | Deliverable | Gate |
| --- | --- | --- |
| **P1** | Subject-data registry + `check-subject-data-coverage` CI latch across Server & KB schemas | Ships standalone; zero behavior change. |
| **P2** | Subject resolution + read-only `plan` (`aimee privacy map/plan`, `/v1/privacy/plan`) | Non-destructive by contract. |
| **P3** | `approve` / `execute` / `verify` + Vault-signed receipts building on shipped erasure intents | Extends `user_memory_erasure_intents` restore guard to KB stores. |
| **P4** | Portability export bundle with joint-record redaction/exclusion | Joint-record export policy finalized. |
| **P5** | Art. 18 restriction & rectification integrated with Go `memory` recall decision records | Depends on recall decision record contract. |

## Acceptance criteria

- **CI coverage latch:** Adding an unclassified `CREATE TABLE` to either `server-go/modules/aimee/families/` or `src/modules/kb/c/schema.sql` fails `check-subject-data-coverage`.
- **Fail-closed partiality:** An unclassified or unreachable store forces `plan`, `receipt`, and `verify` to report explicit partiality, never clean success.
- **Cascade & restore verification:** Erasing a parent removes every `derived` child row and vector point; restoring an older snapshot and running `ReplayErasureIntents` keeps erased records unservable; re-ingesting erased text is blocked/quarantined.
- **Idempotency & authority:** Replaying `execute` with the same request ID is strictly idempotent; stale plan approvals fail; `execute` is rejected for unauthenticated or non-human agent callers by `execution-policy`.
- **Non-content audit proof:** Automated tests assert zero subject content bytes appear in WORM audit rows or signed receipts.
