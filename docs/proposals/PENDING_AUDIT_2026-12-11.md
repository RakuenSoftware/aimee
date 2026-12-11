# Pending and accepted proposal audit — 2026-12-11

User-directed full review of all `docs/proposals/pending/` proposals (99 on `testing`) and 1 `docs/proposals/accepted/` proposal against the current `testing` architecture:

- **Go-first module doctrine** (`docs/ARCHITECTURE.md`): C owns only the event bus, mTLS/MCP/external ingress, HTTP `/v1` surfaces, and the audit/governance tap; all domain logic and state belong in Go modules under `server-go/modules/`.
- **Unified PostgreSQL transport** (`docs/DB.md`, `docs/DB1.md`): `server-go/modules/postgres` (principal `28`) serves both Server and KB; `server-go/modules/aimee` (principal `30`) serves all 19 DB1 families; DB2/KB_STORE, native libpq, and SQLite DB1 are retired.
- **Governed outbound egress** (`docs/modules/egress.md`): required Go `egress` module (principal `32`) owns outbound HTTP/SSE for Go modules.
- **Replaceable memory backends & MR-01–18 baseline** (`docs/modules/memory.md`): pure-Go `memory` module in Server (`store=user`) and KB (`store=kb`) placements with native, Cognee, and Hillock backends.
- **Canonical IR sole path & push-not-poll**: legacy C IR bypasses are retired and guarded by `scripts/check_ir_bypass.py`; event-driven bus notifications (`D14`), doorbells (`D13`/`D15`), and demand-driven readiness are active.
- **Pure-Go config & plugin modules**: external `aimee-module-config` and bus-routed `server-go/modules/mcp/` plugin host.

## Summary

- **Reviewed:** 100 proposals on `testing` (99 `pending/`, 1 `accepted/`).
- **Moved to `docs/proposals/rejected/`:** 24 proposals (retired DB1/DB2 targets, already-shipped work, superseded drafts, or refuted/stale one-off audits). Every rejected file carries `- **State:** rejected`, an evidence-backed rejection rationale, and preserved archived-parent references where applicable.
- **Rewritten / refreshed for current system:** 76 proposals (75 in `pending/`, 1 in `accepted/` — `accepted/repetition-collapse-guardrail.md`). Every rewritten proposal aligns owners, bus/egress/postgres boundaries, file paths, and acceptance criteria with the current `testing` codebase, following the anti-over-rejection rule in `REJECTION_AUDIT_2026-08-15.md`.
- **Machine manifest:** `PENDING_AUDIT_2026-12-11.tsv` reconciles all 143 tracked rows (75 live pending, 25 total rejected including `event-bus-third-language-conformance.md`, plus archived `done/` records).

## Newly rejected proposals (24)

| Proposal | Reason |
| --- | --- |
| `rejected/config-t-test-and-accessor-safety-residual.md` | `legacy_config_record`/`legacy_config_read` and C config sources are deleted; `scripts/check-config-module-boundary.py` enforces pure-Go `aimee-module-config`. |
| `rejected/db1-as-a-go-module.md` | Superseded by `done/one-postgres-store-module.md`; all 19 DB1 families run in Go `aimee` + `postgres` over PostgreSQL. |
| `rejected/db1-daemon-side-tables.md` | Resolved and migrated to `server-go/modules/aimee/families/{pki,mgmt_nonce,mgmt_jwks}.go`; `db1_conn()` deleted. |
| `rejected/db1-guardrail-state-shape.md` | Resolved and migrated to `server-go/modules/aimee/families/guardrail_state.go`. |
| `rejected/db1-health-is-a-heartbeat-not-a-probe.md` | Resolved; `db1_store_probe()` live in `src/db1_store_probe.c`. |
| `rejected/db1-identity-family-blockers.md` | Resolved; `identity` and `jti_replay` live in `server-go/modules/aimee/families/`. |
| `rejected/db1-module-vendored-cjson.md` | Decided/implemented via `c_build.vendor_sources`; C `src/modules/{db1,db2}` deleted. |
| `rejected/db1-structured-payloads.md` | Shipped across all 19 DB1 families; C/SQLite DB1 deleted. |
| `rejected/db1-the-connection-nobody-uses.md` | Resolved; `src/db1/` and SQLite `db1_init()`/`db1_conn()` removed. |
| `rejected/db1-the-go-wfe-still-opens-the-file.md` | Resolved; `server-go/internal/db1/` replaced by `workflowstore` + `server-go/aimee` over bus/PostgreSQL. |
| `rejected/db1-transactions-across-the-boundary.md` | C WFE and SQLite DB1 removed; Go `lifecycle*.go` uses atomic handlers with schema-scoped PG advisory locks. |
| `rejected/db1-wire-capability-survey.md` | Superseded historical survey; all 19 families migrated to Go `aimee`. |
| `rejected/db2-as-a-go-module.md` | Retired and superseded by `done/one-postgres-store-module.md`; `KB_STORE` / DB2 / DB3 removed. |
| `rejected/dedicated-extraction-model-curator-tier-a.md` | Empirically refuted in `docs/SYNTHESIS_MODELS.md`; Tier-A/Tier-B split removed from `src/kb_curator_provider.c`. |
| `rejected/eval-temp-store-schema-relocation.md` | Legacy C eval temp store deleted and replaced by Go `postgres.OpenEvaluationStore` and `aimee-memory-eval`. |
| `rejected/kb-optional-module-composition.md` | Shipped since 0.4.2: unified image, immutable role identity, Go `server`/`kb` compositions, standalone Server, opt-in LUKS2. |
| `rejected/mirror-sync-fails-on-a-large-client-diff.md` | Fixed and shipped in commit `137ff435d` via chunked mirror sync (`rc_ship_client_diff` / `cli_v1_mirror_sync_chunked`). |
| `rejected/plugin-modules-and-dynamic-command-registration.md` | All 6 slices shipped (`server-go/modules/mcp/`, `src/module_commands.c`, `POST /v1/commands/<group>.<verb>`). |
| `rejected/proposal-retrieval-context-contract.md` | Implemented and superseded by MR-07 (`done/memory-reliability-07-task-exploration-contracts.md`); Part II targeted deleted C code. |
| `rejected/proposal-supersession-hygiene.md` | Implemented and superseded by `CONTRIBUTING.md`, `scripts/check-proposal-reconcile.py`, `scripts/check-proposal-links.py`, and `scripts/check_pending_audit_manifest.py`. |
| `rejected/security-compliance-audibility-governance-audit-2026-08-26.md` | Stale point-in-time audit; 31 findings remediated and remaining items tracked in dedicated pending proposals. |
| `rejected/thin-client-capability-advertisement.md` | Superseded by shipped `GET /v1/cli/manifest`, bus `DCMD`/`DCMR`, `GET /v1/capabilities`, and active thin-client proposals. |
| `rejected/web-search-fanout-resilience-accounting.md` | Shipped in commit `b46d6e3bb` (`src/server/web_search.c`, `web_search_breaker.c`, `web_search_fuse.c`). |
| `rejected/webchat-project-lifecycle.md` | Shipped in PRs #1335 and #1341; server-local delete intentionally decoupled from multi-tenant KB purge in #2260. |

## Accepted proposal (1)

- `accepted/repetition-collapse-guardrail.md`: kept in `accepted/` and rewritten for the current system (detector/intervention policy owned by Go `response-composition`, calibration by `learning`/`providers`, telemetry by `observability`, and C `src/server/aimee_ir_serve.c` / `anthropic_http.c` / `src/modules/translation/aimee_ir_stream.c` limited to mechanical relay/holdback adapters).
