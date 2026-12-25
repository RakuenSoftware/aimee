# User-selectable fusion: surface and policy residual

- **State:** pending
- **Updated for current system:** 2026-12-11

**Archived parent:** [`user-selectable-fusion-mode.md`](../done/user-selectable-fusion-mode.md)

## Current codebase state

Part of the user-facing fusion-mode surface has already shipped:

- **Config & accessors:** `kb_fusion_mode` (`rrf` | `static_alpha` | `dynamic_alpha`) is wired in `src/clients/config_client_accessors.c` (`config_kb_fusion_mode`, `config_set_kb_fusion_mode`), `src/headers/kb.h`, and `src/modules/kb_client/kb_client.c`.
- **CLI override:** `aimee kb search --fusion-mode <mode>` is wired in `src/cmd_kb.c:192-215`, `src/cli_v1_routes.c:1194`, `src/server/cli_argspec_defs_data.h:209`, and `src/server/server_state.c:195`.
- **Runtime-web settings:** `runtime-web/settings.go:32` and `frontend/src/pages/Settings.tsx` / `frontend/src/pages/settingsHelp.ts` expose `kb_fusion_mode` as an enum setting, and `frontend/src/pages/Dashboard.tsx:372` shows `graph_fusion_enabled`.

What **remains unimplemented**:

1. **Effective-mode reporting across CLI and web search surfaces:** Search responses do not consistently report `requested_fusion_mode` vs. `effective_fusion_mode` and fallback reason (e.g., when `dynamic_alpha` falls back to `rrf` due to missing calibration/health) in both CLI output and `runtime-web` / KB console UI.
2. **Evidence-backed recommendations:** No operator-facing recommendation compares measured recall/precision/latency provenance across modes; operators must guess which mode to pick.
3. **Per-scope override policy and authorization:** No Go `execution-policy` / `memory` rule governs which principals or scopes may override fusion mode per query versus inheriting deployment policy.
4. **Operator health, fallback, and benchmark provenance:** `runtime-web` and `control-web` do not surface fusion fallback counts, signal health, or benchmark provenance alongside the setting.
5. **Code-search fusion variant:** No explicit decision and parity-tested implementation exists for whether code search (`kb` code index + graph fusion) shares the same fusion-mode enum or defines a dedicated code-search fusion contract.

## Ownership and Module Doctrine alignment

- **Go `memory` (`server-go/modules/memory/`)** and **KB retrieval** own effective fusion-mode resolution, fallback reasons, and provenance metadata in retrieval envelopes.
- **Go `execution-policy` (`server-go/modules/execution-policy/`)** owns per-scope authorization for query-time fusion overrides (fail-closed on disallowed overrides).
- **Go `benchmarks` (`server-go/modules/benchmarks/`)** and **Go `observability` (`server-go/modules/observability/`)** own benchmark provenance and content-free fallback/mode counters.
- **`runtime-web/` & `frontend/src/`** render requested vs. effective mode, health/fallback diagnostics, and evidence-backed recommendations without duplicating retrieval policy.

## Remaining deliverables and acceptance criteria

1. **Effective-mode and fallback reporting:** Every memory/KB search response (CLI `--json` + human printer, `/v1` API, and web UI) reports `requested_fusion_mode`, `effective_fusion_mode`, and typed `fallback_reason` (empty when no fallback occurred), verified by unit and API tests.
2. **Per-scope override authorization:** Go `execution-policy` enforces per-scope fusion-override policy; unauthorized override attempts fail closed with a typed denial rather than silently downgrading.
3. **Evidence-backed recommendations & operator diagnostics:** Expose fusion fallback rates, retrieval-signal health, and benchmark provenance on `runtime-web` / `control-web` and CLI diagnostics; recommendations cite concrete benchmark/run evidence rather than silently mutating config.
4. **Code-search variant decision & parity tests:** Explicitly decide and document code-search fusion behavior (shared enum vs. code-specific variant) in `docs/modules/kb.md` and `docs/modules/memory.md`, backed by parity tests covering lexical, vector, and graph-fusion code queries.
