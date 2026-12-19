# Proposal: Org-data connectors and source ingestion

- **State:** pending
- **Author:** JBailes
- **Date:** 2026-07-07
- **Updated for current system:** 2026-12-11
- **Charter roles:** Extract (source half of Normalize), Classify-Score (source-kind and document-kind intake classification), Enforce (Vault-backed auth, egress policy, scope mapping, PII and poison gating), Gate-Promote (reuse existing KB document/curator lifecycle), Persist (durable per-source sync cursors and provenance).

## Problem

[`docs/KNOWLEDGE.md`](../../KNOWLEDGE.md) describes an optional shared KB that turns shared sessions, documents, code, and explicit facts into a scoped corpus with provenance, retrieval, and curation. Today, KB ingestion is exclusively file-, PDF-, and code-push oriented:

- `aimee kb docs push`, structured PDF ingestion, and code indexing ingest what a client hands to them;
- no connector exists in `src/` or `server-go/` to pull incrementally from organizational systems of record (issue trackers, team chat, wikis/doc stores, email).

As a result, cross-domain knowledge queries (e.g., linking support issues or architectural decisions in tickets/wikis to code) require manual export and upload.

## Goal

Provide a thin, uniform **connector contract** in Go that pulls incrementally from external organizational sources through governed `egress`, enforces Vault credentials, scope mapping, structural document inspection, and poison/PII gating on intake, and feeds normalized documents into the existing KB content-push ingestion pipeline with zero new downstream storage or curation machinery.

## What already exists (reuse, do not rebuild)

- **Document ingestion & structural inspection:** KB HTTP document ingestion (`src/kb/http/kb_http_ingest.c`), structured PDF evidence layer ([`structured-pdf-ingestion-and-evidence-layer.md`](../done/structured-pdf-ingestion-and-evidence-layer.md)), document lifecycle ([`evidence-lifecycle-p3-document-lifecycle-contract.md`](../done/evidence-lifecycle-p3-document-lifecycle-contract.md)), and bounded OOXML/HTML structural inspection (`AIMEE_KB_DOCUMENT_INSPECTION`).
- **Ingest safety & scope lattice:** Poison gate, PII sensitivity tiers, and placement-enforced scopes (`global`, `workspace`, `project` on KB; `user` strictly local to Server — see [`docs/KNOWLEDGE.md`](../../KNOWLEDGE.md) and [`docs/modules/memory.md`](../../modules/memory.md)).
- **Governed outbound transport & credentials:** `server-go/modules/egress` ([`docs/modules/egress.md`](../../modules/egress.md)) owns all outbound HTTP/SSE with DNS pinning, destination allowlists, size/timeout bounds, and attested Vault credential resolution.
- **PostgreSQL transport:** `server-go/modules/postgres` ([`docs/modules/postgres.md`](../../modules/postgres.md)) owns all connections and transactional migrations.

## Design

### 1. Uniform connector contract (Go)

Define a bounded Go connector interface (in a new Go connector package under `server-go/modules/kb/` or an explicit optional connector module following Module Doctrine):

- `Kind() string`: stable identifier (`jira`, `github-issues`, `slack`, `confluence`, `imap`, etc.).
- `ListSince(ctx, cursor) ([]ItemRef, NextCursor, error)`: enumerate items changed since the last durable cursor.
- `Fetch(ctx, ref) (RawItem, error)`: retrieve bounded bytes and source metadata over `server-go/modules/egress`.
- `ToDocument(raw) (NormalizedDocument, error)`: map to the KB content-push document envelope (`source_uri`, body, author, timestamps, source metadata, content hash) so downstream normalization, chunking, indexing, and optional `kb-synthesis` treat it identically to an uploaded document.

Adapters are intentionally thin: no bespoke chunking, embedding, deduplication, or extraction logic inside a connector.

### 2. Initial adapter set (domain breadth)

Start with four thin adapters covering distinct organizational domains:

1. **Issue tracker** (GitHub Issues / Jira) — engineering and product tickets/decisions.
2. **Team chat** (Slack) — thread-aware `ToDocument` mapping each thread to one coherent document.
3. **Wiki / doc store** (Confluence / Notion) — runbooks, policies, design docs.
4. **Email** (IMAP / local maildir fixture) — lowest-common-denominator correspondence, testable offline without a vendor account.

### 3. Incremental sync and supersession

- Persist per-source cursors (`connector_sync_cursors`) in PostgreSQL through `server-go/modules/postgres`, storing source ID, opaque watermark, last sync status, and item counts.
- Edited items retain the same `source_uri` and supersede prior document versions via the existing KB document lifecycle (no duplicate accumulation).
- Sync runs are resumable and bounded by per-run item, byte, and time caps.

### 4. Fail-closed intake enforcement

Every connector item passes four gates before entering KB storage:

1. **Vault credentials + `egress` allowlist:** All connector tokens/OAuth credentials stay in Vault and are injected only by `server-go/modules/egress` against explicitly configured origins. Connectors never open raw network sockets or log secrets.
2. **Source → scope mapping:** Operators bind each configured source to an explicit KB scope (`workspace` or `project`; personal sources remain on Server `user` placement and never leak into KB). An unmapped source fails closed and never defaults to `global`.
3. **Structural inspection & poison gate:** Rich payloads pass through the KB structural inspector and lexical poison gate before staging.
4. **PII sensitivity gating:** Extracted facts inherit existing PII sensitivity tiers and fail closed on unknown relations.

### 5. Operator surface

- `aimee kb connect <kind> ...` — register a source, Vault credential handle, allowed origin, and explicit scope mapping.
- `aimee kb sync <source> [--dry-run]` — pull incremental delta (`--dry-run` previews item counts and enforcement verdicts without writing to KB).
- `aimee kb sources` — list configured sources, cursors, last-sync status, and item counts.
- Periodic syncs reuse existing scheduling/workflow mechanisms rather than adding a new scheduler daemon.

## Ownership and Module Doctrine alignment

- **Orchestration, adapters, cursor state, and intake policy:** Go-owned under `server-go/`, communicating strictly over the event bus.
- **Network calls:** Strictly through `server-go/modules/egress` with dedicated caller principal, destination allowlist, DNS pinning, and Vault helper credential injection.
- **Storage:** Strictly through `server-go/modules/postgres` (no direct SQLite/libpq or DB2 paths).
- **KB ingest boundary:** Documents enter KB via the typed `/v1` content-push surface and emit content-free audit intents into the existing WORM path.

## Acceptance criteria

- **Contract & breadth:** The Go connector interface is implemented by at least two adapters from the initial set (including an offline-testable IMAP/maildir fixture and a canned issue-tracker fixture) with zero downstream pipeline changes.
- **End-to-end & incremental:** Fixture sources ingest through connector → KB document ingest → searchable chunks with `source_uri` provenance intact; a second sync with no changes pulls zero items; an edited item supersedes rather than duplicates its prior document.
- **Fail-closed enforcement:** An unmapped source is refused (never defaults to `global`); a planted adversarial payload is blocked by the poison/structural gate; PII-tiered facts are withheld from unauthorized shared-scope recall; `--dry-run` writes zero rows.
- **Egress & Vault hygiene:** All outbound connector HTTP calls cross `server-go/modules/egress` with attested credentials; unit/integration tests prove no raw socket dialing and no credential leakage in logs or audit records.
- **Cross-domain fixture:** With an issue-tracker fixture and code repository both ingested, a cross-source query returns cited evidence from both sources.

## Non-goals

- Rebuilding normalization, chunking, embedding, synthesis, poison gating, or Vault custody.
- Exhaustive vendor coverage (additional vendors are thin adapters against the same interface).
- Bypassing `server-go/modules/egress` or Server/KB personal-vs-shared placement boundaries.
