# Proposal: Scoped payload encryption for document and memory bodies with searchable projections

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Original scope agreed:** 2026-09-06 (refreshed 2026-12-11 to reflect shipped opt-in LUKS2 PostgreSQL storage and current Go-module ownership)
- **Related:** [`vault-bus-only-access.md`](vault-bus-only-access.md), `docs/STORAGE_TIERS.md`, `docs/DATA_GOVERNANCE.md`.
- **Charter roles:** Enforce / Constrain-Verify.

## Current codebase baseline (what already shipped)

Whole-database at-rest encryption via Linux LUKS2 has **already shipped as opt-in storage** (`docs/ARCHITECTURE.md`):

- **Opt-in LUKS2 PostgreSQL storage (`server-go/modules/postgres/storage/`):** `volume_linux.go`, `unlock_linux.go`, `migration_linux.go`, `plain_linux.go`, and `cmd/aimee-postgres-storage` support `AIMEE_POSTGRES_STORAGE=plain` (default) and opt-in `AIMEE_POSTGRES_STORAGE=luks` via `compose.luks.yaml` and `compose.kb.luks.yaml`.
- **Vault-custodied LUKS key:** `src/modules/vault/vault_env_bootstrap.c` (`postgres`/`luks` server principal) provisions and unlocks the LUKS2 volume key without requiring TPM, verified by `src/tests/test_vault_bootstrap.c`, `tests/e2e/postgres-luks-e2e.py`, and `tests/e2e/postgres-plain-e2e.py` in CI T2.

What has **not** shipped yet is **scoped application/column payload encryption** that separates the authority to *search* from the authority to *decrypt* document and memory bodies:

- Memory writes (`server-go/modules/memory/`) and KB document writes (`src/modules/kb/c/kb_payload.c`) still persist plaintext bodies in PostgreSQL text columns.
- `src/modules/kb/c/schema.sql` still stores plaintext `memories_code_fts_text = key || ' ' || content`.
- Search and payload retrieval share the same runtime database role and lack distinct search vs payload-decrypt identities.
- Nested per-scope Vault envelopes (Global → Workspace → Project) and `pgcrypto` `pgp_sym_encrypt_bytea` / `pgp_sym_decrypt_bytea` body encryption are not yet implemented.

## Architecture and Module Doctrine ownership

- **Go `postgres`** (`server-go/modules/postgres/`) owns PostgreSQL connections, role separation (distinct search, payload-reader, ingestion, and migration identities), `pgcrypto` column encryption/decryption queries, and schema migrations for both Server and KB.
- **Go `memory`** (`server-go/modules/memory/`) owns candidate-only search orchestration, search-projection updates, and separately authorized payload resolution.
- **Core `vault`** (`src/modules/vault/`, `src/kb/kb_vault_protected_use.h`, `src/modules/vault/vault_kek_cache.h`) owns independent Global, Workspace, and Project scope keys, nested AES-GCM envelope wrapping/unwrapping, protected-use key release, and bounded cache invalidation on lock/seal/revocation.
- **Go `execution-policy`** (`server-go/modules/execution-policy`, principal `17`) authorizes whether a caller may search metadata/projections versus decrypt scoped bodies or export plaintext.

## Five required controls

### 1. Search returns candidates; authorized reads decrypt bodies

- Separate the **search identity** (database role with read access to metadata, `tsvector`, fragment arrays, and vector indexes only) from the **payload-reader identity** (authorized to invoke `pgcrypto` decryption with Vault-unwrapped per-record data keys).
- Search returns candidate IDs, versions, scores, and permitted metadata; it holds zero body-decryption authority.
- Authorized payload reads resolve selected candidates and run content-dependent ranking, substring verification, and snippet extraction.

### 2. Vault retains scope keys internally (all-applicable-keys envelope)

| Record scope | Required independent scope keys |
| --- | --- |
| Global | Global |
| Workspace | Global + owning Workspace |
| Project | Global + owning Workspace + Project |

- Each body revision is encrypted once with a fresh random 32-byte data key using `pgcrypto` `pgp_sym_encrypt_bytea` / `pgp_sym_decrypt_bytea` (AES-256, integrity enabled, compression disabled, `s2k-mode=3,s2k-count=65536`), with a versioned length-prefixed context header binding `(record_id, owning_scope, field_purpose, payload_revision)`.
- Vault wraps that data key in nested AES-GCM layers (Project → Workspace → Global, omitting inapplicable layers) with independent random scope keys (never hierarchical derivation or alternative wraps) and authenticated associated data binding record identity, owning scope, field purpose, payload revision, and key revision.
- Callers never receive scope keys; only the admitted PostgreSQL execution path receives a short-lived per-record data key after Vault verifies actor, scope, purpose, freshness, and revocation.

### 3. Metadata tampering cannot grant payload access

- Row labels and caller-supplied scope fields identify the record; they confer zero decryption proof.
- Vault validates ownership and current authorization grants outside ordinary content-row write privileges before unwrapping.
- Authorized scope moves/sharing rewrap envelopes and bump payload/search versions atomically; envelope swaps, row relabeling, and revoked-grant replays fail closed.

### 4. Eliminate retained plaintext body copies and preserve search

- Convert memory bodies, KB documents, extracted text, chunks, memory units, quoted excerpts, and persisted caches to encrypted payloads; remove plaintext `memories_code_fts_text`.
- Maintain explicit `tsvector` lexical projections and GIN-indexed overlapping 1-, 2-, and 3-character fragment arrays (`text[]`) atomically with writes/updates/deletes so lexical and substring (`LIKE`/`ILIKE`) queries remain exact via bounded candidate probing (e.g., 512-ID probe threshold falling back to full metadata-ordered authorized scan without undisclosed truncation).
- Preserve vector indexes over embeddings under opt-in LUKS2 storage (encrypted vector-column scans remain an explicit non-default benchmark alternative).
- Ensure logical exports (`deploy/container/aimee-kb-db-export.sh`) preserve encrypted envelopes unless an explicitly authorized plaintext export policy is invoked; audit logs and temp files must never leak plaintext bodies or keys.

### 5. Bound active key cache and runtime DB roles

- Extend `vault_kek_cache` to load only active scopes with bounded capacity/TTL, checking actor, purpose, expiry, and revocation on every use, and cleansing memory on lock, seal, rotation, fork, or shutdown.
- Enforce non-superuser, `NOBYPASSRLS`, non-owner runtime PostgreSQL roles (`db2_hardening.c` / `server-go/modules/postgres/runtime_policy.go`) for both Server and KB; reject startup if search and payload roles are interchangeable or overprivileged.

## Benchmark reference

Existing Docker/PostgreSQL 18.6 measurements in `benchmarks/encryption/results/2026-09-06-253/report.md` (100k 4 KiB bodies on LUKS2) established: warm lexical search 1.82 ms vs 0.25 ms, selective substring 4.54 ms vs 1.24 ms, short-literal no-match 0.06 ms with 1/2/3-char projections + candidate probe, and 2.37 µs wrap / 1.33 µs unwrap for 3-layer AES-GCM scope envelopes. End-to-end service latency with Vault IPC, migration, and key rotation must be benchmarked before enabling payload encryption by default.

## Implementation slices

1. **Contracts & envelope format:** Freeze scope-ownership mapping, nested AES-GCM envelope v1, `pgcrypto` payload header format, and field inventory.
2. **Vault protected-use & cache lifecycle:** Implement independent scope keys, nested wrap/unwrap, grant verification, and `vault_kek_cache` lock/seal/revocation invalidation.
3. **Role separation & Go `postgres` integration:** Provision distinct search, payload-reader, ingestion, and migrator roles and startup assertions in `server-go/modules/postgres`.
4. **Encrypted storage & search projections:** Convert Go `memory` and KB document writers/readers, remove `memories_code_fts_text`, and add `tsvector` + 1/2/3-char GIN fragment projections with bounded candidate probe.
5. **Resumable migration & verification:** Add checkpointed plaintext→encrypted conversion, historical plaintext cleanup accounting, and full negative/tamper/rotation/crash-recovery acceptance tests.

## Acceptance criteria

- **Authority separation:** Search identity completes lexical/substring/vector candidate queries and is denied any plaintext body fetch or decryption operation; authorized payload-reader returns exact matching bodies.
- **Cryptographic integrity:** Wrong/missing scope key (Global, Workspace, or Project), ciphertext swap, whole-envelope swap, row relabeling, forged scope, and expired/revoked grants all fail closed with non-content audit records.
- **Search parity:** Result IDs, ordering, and scores match plaintext baselines across partial words, punctuation, escaped wildcards, Unicode, short/empty inputs, OR branches, updates, deletes, and multi-batch pages with zero silent truncation.
- **No plaintext leaks:** Distinctive ingested bodies do not appear in plaintext in database columns, `memories_code_fts_text`, logical dumps (default mode), temporary files, or audit/diagnostic logs.
- **Cache & role hardening:** Lock, seal, revocation, expiry, shutdown, and fork cleanse cached scope keys; startup rejects overprivileged or merged search/payload database roles.
