# Proposal: Memory auto-population: feedback→rules, promotion, gated extraction (Proposal 2 Phase 4)

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Follow-up to:** [memory-db1-db2-architecture.md](../done/memory-db1-db2-architecture.md) (deferred §4 Phase-4 auto-population, split by risk per that proposal's R4 roundtable and hardened through R1–R3 roundtables).

## Thesis

Explicit memory capture (`store=user` on Server PostgreSQL `user_memories`; `store=kb` on KB PostgreSQL `memories` and `rules`) is shipped, along with authority-preserving mutations (`mutations.go`, `correction_proposals.go`, `personal_proposals.go`) and MR-14 proposal-only hygiene (`hygiene_run.go`). What remains unimplemented is **automatic population**: turning collected signals (feedback, recurring episodes, transcript evidence) into durable, correctly scoped memory without a human typing every entry.

Because auto-written identities and org rules enter high-primacy brief context (and for `store=kb`, affect every user), every producer is **default-off, structurally quarantined, and hard-capped at `soft` / advisory authority**.

## Non-negotiable structural invariants (from Proposal 2 and R1–R3)

1. **No automated pipeline can ever mint a `hard` rule — enforced structurally in PostgreSQL, not just in Go code.** Every auto-populated write is capped at `directive_type='soft'` / advisory tier, AND a PostgreSQL `CHECK` constraint / trigger in both Server (`user_memories`) and KB (`rules` / `memories`) rejects any `auto_extracted` / quarantine-provenance row with `directive_type='hard'`. Provenance is stamped only by the trusted Go quarantine-release handler in `server-go/modules/memory/` using verified admission context.
2. **Precedence lattice:** hard org rules → verified human captures → soft org defaults → **untrusted advisory** (auto-extracted / quarantine-released rows, repo-file conventions). Auto-population writes only to the lowest tier.
3. **Scope is a privacy boundary:** Personal data (`store=user`) must never land in shared KB (`store=kb`). When extraction is unsure of scope on a single-user turn, it defaults to `store=user` quarantine; on a **multi-speaker transcript with ambiguous speaker/subject**, it writes `scope='unknown'` and a PostgreSQL `CHECK` constraint forbids releasing any `scope='unknown'` candidate without explicit operator `--scope` assignment.
4. **Quarantine is structurally isolated from recall:** Candidates land in a dedicated `memory_candidates` quarantine table. No recall selector in `server-go/modules/memory/` (`shared_recall.go`, `served_view_store.go`, `briefing.go`, `data.go`, `typed_context.go`) may ever query `memory_candidates`.
5. **Quarantine is a sensitive store:** PII-flagged candidates carry `sensitivity='pii'`, render redacted previews in list views, require `CAP_MEMORY_ADMIN` plus an audited `--reveal` to inspect raw text, and expire automatically at `ttl_at`.

## Current codebase foundation (verified 2026-12-11)

The retired C/DB2 seams named in the original draft (the former DB1 C user-memory store, C PII/fact gates, and legacy C recall selectors) are gone. Current Go foundations to reuse:

- **Go `memory` owner (`server-go/modules/memory/`):** Owns both `server` (`store=user`, `user_memories`) and `kb` (`store=kb`, `memories`, `rules`) placements, PII/write/content gates (`content_gate.go`, `mutations.go`), correction-proposal review (`correction_proposals.go`, `personal_proposals.go`), and MR-14 hygiene (`hygiene_run.go`).
- **Go `postgres` provider (`server-go/modules/postgres/`):** Owns all SQL connections, transactions, and migrations (`src/modules/kb/c/schema.sql` already has `rules` with `polarity`, `weight`, `domain`, `directive_type`, `expires_at`, `last_reinforced_at`).
- **Capability and audit surfaces:** `CAP_MEMORY_ADMIN` already exists (`src/headers/server.h`, `src/server/auth/server_auth.c`, `src/server/mcp/server_mcp_memory_gate.c`); `server-go/modules/audit/` and `kb_audit_outbox` own tamper-evident WORM audit intents.
- **Browser Memory Center:** Already provides a store-separated (`Personal (local)` vs `Knowledge base`) review queue for correction proposals.

## Design (pure Go `memory` + `learning` + `postgres` + `audit` over the event bus)

### 1. Quarantine store and review surface (ship first)

- Add a `memory_candidates` table (in Server PostgreSQL for `store=user` candidates and KB PostgreSQL for `store=kb` candidates — preserving physical Server/KB separation rather than mixing personal data into KB): `{id, kind, key, content, scope_type, scope_value, confidence, evidence_ref, provenance, sensitivity, content_hash, ttl_at, state (pending|approved|rejected|expired)}`, with a `UNIQUE` partial index on `content_hash WHERE state='pending'` to prevent queue flooding.
- Expose a dedicated namespace (`aimee memory quarantine list|approve|reject|edit`, plus Memory Center tab) gated structurally by `CAP_MEMORY_ADMIN`:
  - `list`: shows redacted previews for `sensitivity='pii'`; raw content requires `--reveal` (re-checks `CAP_MEMORY_ADMIN` and emits an audit event).
  - `approve <id> [--edit "..."] [--scope ...]`: releases through the existing Go `memory` store path tagged `provenance_category='auto_extracted'` (advisory tier, `directive_type='soft'`). Refuses `scope='unknown'` unless `--scope` is explicitly supplied.
  - `reject <id> [--reason S]`: records a content/fingerprint tombstone (with decay TTL) so the extractor does not re-propose the same rejected candidate.
  - `edit <id> "..."`: modifies draft content before approval.
  - Expiry sweep transitions unreviewed rows past `ttl_at` (default 30d) to `expired` with logged counts.

### 2. Offline extraction → quarantine (default-off: `intelligence.autopopulate.extract.enabled = false`)

- Runs offline (never on the hot turn loop) over recent episodes via Go `learning`/`memory` + `egress`.
- Candidates must pass Go PII/sensitivity classification and a calibrated confidence floor; PII/low-confidence hits stay quarantined or dropped, never auto-approved.
- Multi-speaker ambiguous candidates are written with `scope='unknown'`.

### 3. Feedback → durable org rules via quarantine (default-off: `intelligence.autopopulate.feedback_rules.enabled = false`)

- Routes recurring feedback signals into the **same KB `memory_candidates` quarantine queue** (fail-closed: if quarantine write fails, the signal is dropped and never written directly to `rules`).
- On operator approval, writes a `directive_type='soft'` row to KB `rules` with `expires_at` decay.
- **Anti-self-reinforcement:** `last_reinforced_at` advances only when `source_evidence_ref` passes a Go lineage check proving the new evidence is from a distinct session/source and is not a descendant of the rule's own prior emissions.

### 4. Recurring episode promotion → durable org facts/rules (default-off: `intelligence.autopopulate.promote.enabled = false`)

- Consolidates recurring high-confidence KB `episode` rows into `memory_candidates` with **per-row** (never bulk-batch) operator approval and a per-row WORM audit intent (`kb_audit_outbox`).
- Runs KB typed-fact ontology reconciliation before release so conflicting facts are flagged rather than silently diverged.

## Acceptance criteria

- **Structural quarantine isolation:** Unit and static source-guard tests prove no recall selector in `server-go/modules/memory/` references `memory_candidates`, and quarantined rows never appear in `recall`, `search`, `briefing`, or `memory.serve`.
- **Structural no-hard-rule guard:** PostgreSQL `CHECK`/trigger tests in both Server and KB schemas reject any `auto_extracted` row attempting `directive_type='hard'`.
- **Capability and PII gates:** Mutating quarantine verbs and `--reveal` fail closed without `CAP_MEMORY_ADMIN`; `list` redacts `sensitivity='pii'` previews; `--reveal` emits a WORM audit event.
- **Dedup, scope, and tombstones:** Duplicate pending signals collapse via `content_hash`; approving `scope='unknown'` without `--scope` fails at both Go and PostgreSQL layers; rejected candidates are suppressed from re-proposal; unreviewed rows expire at `ttl_at`.
- **Non-self-feeding rules & per-row promotion:** Feedback rules reject self-descendant reinforcement refs and expire when unreinforced; episode promotion requires per-row approval, runs ontology conflict checks, and commits a WORM outbox intent.
- **Default-off:** With all `intelligence.autopopulate.*` flags disabled, zero extractors run and zero candidates are written.
