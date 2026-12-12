# Embedder sidecar deployment and model-migration residual

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Archived parent:** [`embedder-image-split-and-rebuild.md`](../done/embedder-image-split-and-rebuild.md)

## Delivered foundation

The sidecar split and deployment wiring are now shipped across the current stack:

- `Dockerfile.embedder` builds two independent baked-model mTLS sidecar images (`aimee-embedder-a25m` and `aimee-embedder-nomic`) with stunnel termination, while `Dockerfile.server` (the unified Server/KB application image) carries no PyTorch or embedded weights.
- `compose.yaml` and `compose.kb.yaml` deploy `aimee-embedder` as a separate container on the internal `models` network using `AIMEE_EMBEDDER_VARIANT` (`a25m` or `nomic`) and `AIMEE_EMBEDDER_IDENTITY_DIR` (`/run/aimee-model-tls/embedding/server`).
- `src/config_client_contract.c` emits `AIMEE_EMBEDDER_VARIANT` and `EMBEDDER_MODEL` for managed deployment; `src/tests/test_kb_sidecar_identity.c` verifies KB-issued embedder mTLS identities.
- Go `memory` (`server-go/modules/memory/reembed.go`, `public_reembed.go`) stores versioned embedding generations in an unconstrained `vector` column with per-version dimensions and rebuild/cutover locks, while KB's `src/modules/kb/c/kb_store_reembed.c` and `db_schema.c` (`schema_embedder_model_id`) guard dimension and serving-identity drift.

## Remaining work

1. **Hot-path HTTP/mTLS retrieval latency measurement.** Measure steady-state query embedding latency over the container-network + stunnel mTLS hop (`aimee-embedder-a25m` and `aimee-embedder-nomic`) versus in-container loopback, reporting p50/p95/p99 and verifying the hop stays within an explicit acceptable regression budget on the retrieval hot path.
2. **Attended same-dimension model/pooling/prefix migration with rollback safety.** Turn same-dimension changes (e.g., switching pooling/prefix or between two 384-dim or 768-dim models) into a supported, attended migration across both Go `memory` versioned embeddings and KB-owned vector tables (`src/modules/kb/c/kb_store_reembed.c`), rather than a fresh-DB-only procedure. Preserve an untouched rollback store/generation until post-migration verification passes.
3. **Aligned model-change warnings across all operator surfaces.** Align dimension-change, same-dimension change, and synthesis-model-change warnings across the browser setup wizard (`frontend/`), `aimee config set`, `aimee kb reembed` dry-run plans, and operator docs (`docs/SYNTHESIS_MODELS.md`, `docs/UPGRADING.md`), clearly distinguishing recoverable derived-vector rebuilds from regenerated synthesis text.

## Ownership and Module Doctrine alignment

- **Memory embedding & versioned cutover:** owned by `server-go/modules/memory` (reaching PostgreSQL via `server-go/modules/postgres` and HTTP embedding via `server-go/modules/egress`).
- **KB derived vector tables:** schema and reembed SQL remain under `src/modules/kb/c/` executing solely through `server-go/modules/postgres` sessions.
- **Deployment & warnings:** configuration contracts and operator surfaces (`config`, `control-web`, CLI) present one consistent policy without silent lexical fallback when an embedder is misconfigured or missing identity.

## Acceptance criteria

- A committed, reproducible latency benchmark records hardware, image digests, warm-up, concurrency, and p50/p95/p99 latency for the mTLS sidecar hop (`a25m` and `nomic`) against loopback, with an explicit pass/follow-up budget.
- Managed E2E covers all three deployment choices (`aimee-embedder-a25m`, `aimee-embedder-nomic`, and external `EMBEDDER_URL` with no bundled embedder container) and proves missing/invalid client identity fails loudly with no silent lexical fallback.
- An attended same-dimension migration test upgrades a populated PostgreSQL store, verifies serving-identity and vector-space consistency, proves rollback leaves the prior store intact on failure, and confirms restart stability.
- Wizard, CLI (`aimee config set`, `aimee kb reembed --dry-run`), and docs (`docs/SYNTHESIS_MODELS.md`, `docs/UPGRADING.md`) emit consistent warnings for dimension-change, same-dimension change, and synthesis-model change.
