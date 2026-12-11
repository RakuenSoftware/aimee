# Proposal: Operator audit activity — unified `/v1/audit/activity` surface

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Archived parent:** [`operator-audit-activity-surface.md`](../done/operator-audit-activity-surface.md)
- **Related:** [`governance-attestable-enforcement.md`](governance-attestable-enforcement.md), [`governance-agent-identity-and-artifact-trust.md`](governance-agent-identity-and-artifact-trust.md).
- **Charter roles:** Enforce / Constrain-Verify.

## Problem and residual scope

The archived parent [`operator-audit-activity-surface.md`](../done/operator-audit-activity-surface.md) established the provenance columns (`operator_id`, `content_hash`, timestamps) and WORM audit ledgers (`src/modules/audit/`, KB PostgreSQL `kb_audit_event` + `aimee-kb-worm`), and `aimee audit` exposes integrity operations (`verify`, `checkpoint`, `seal`). However, **no unified `/v1/audit/activity` route or `aimee audit activity` CLI command exists** in the current checkout (`api/openapi-v1.yaml`, `src/`, `server-go/`). Operators still lack a scoped, paginated, authorization-enforced read surface that joins governed actions with provenance-bearing operational events and explicitly reports degraded or missing sources.

## Current architecture and ownership

Under the Module Doctrine (`docs/ARCHITECTURE.md`):

- **Go `audit` / `governance` + Go `postgres`** (`server-go/modules/audit/`, `server-go/modules/governance/`, `server-go/modules/postgres/`) own the read-only activity query composition, cursor pagination, actor/tenant filtering, and degraded-source reporting over PostgreSQL and the daemon WORM ledger. Neither C HTTP handlers nor CLI binaries open PostgreSQL directly.
- **Go `execution-policy`** (`server-go/modules/execution-policy`, principal `17`) enforces scoped audit-read capabilities (`audit:self`, `audit:tenant`, `audit:global`) so an ordinary read-only bearer cannot enumerate another actor's or tenant's activity.
- **C `/v1` HTTP boundary** (`src/kb/http/`, `src/server/`) exposes the typed `GET /v1/audit/activity` route (declared in `api/openapi-v1.yaml`), authenticates the caller, forwards the verified principal/capability over the event bus, and returns the bounded response.
- **Thin client (`aimee`)** exposes `aimee audit activity` with human-readable table rendering and `--json` machine-readable output.

## Remaining deliverables

1. **Unified `/v1/audit/activity` contract.** Define `GET /v1/audit/activity` in `api/openapi-v1.yaml` (covered by `v1-method-coverage` and conformance checks) returning the grouped union of governed-action WORM records and provenance-bearing operational events (memory/document mutations, decisions, workflow/trigger/delegate activity) without creating a duplicate write store.
2. **Deterministic pagination, filters, and retention semantics.** Support filters (`actor`, `tenant`/`team`, `project`/`scope`, `action`, `verdict`, `since`, `until`), stable opaque keyset cursors (`limit`, `cursor`) ordered deterministically by `(ts DESC, source_id DESC, seq DESC)`, and explicit retention/window boundaries matching `docs/DATA_GOVERNANCE.md`.
3. **Actor and tenant isolation.** Enforce server-side identity binding:
   - `audit:self`: caller sees only records where they are the actor or subject scope;
   - `audit:tenant`: tenant/team admin sees only records bound to their authorized tenant/team;
   - `audit:global`: operator/auditor-only capability for cross-tenant views;
   - every audit read is itself recorded as a non-content audit event.
4. **Explicit degraded/missing-source reporting.** Include a top-level `sources` status object (e.g., `server_worm`, `kb_worm`, `provenance_store`, `legacy_audit_log`) reporting `ok | degraded | unavailable | disabled` and any truncation/window gaps, so an unavailable source never looks like an empty/clean activity window.
5. **CLI surface (`aimee audit activity`).** Add `aimee audit activity [--actor ...] [--scope ...] [--since ...] [--until ...] [--limit ...] [--cursor ...] [--json]` calling `/v1/audit/activity`, preserving `verify`, `checkpoint`, and `seal` unchanged.

## Acceptance criteria

- **Schema & conformance:** `/v1/audit/activity` is declared in `api/openapi-v1.yaml` and passes API conformance and route-coverage checks.
- **Authorization & isolation:** Cross-actor and cross-tenant negative tests prove `audit:self` and `audit:tenant` callers cannot read foreign rows, spoof query parameters to widen scope, or bypass isolation via pagination/aggregates; `audit:global` rejects non-auditor principals.
- **Deterministic ordering & cursors:** Iterating pages under concurrent writes produces stable ordering with no silent skips or duplicates for immutable historical rows; malformed or tampered cursors return `400`.
- **Degraded-source honesty:** Disabling or unplugging one backing store returns explicit `degraded`/`unavailable` source status rather than a silently complete empty result.
- **CLI & privacy:** `aimee audit activity --json` emits stable machine-readable output; no raw tool arguments, credentials, or private memory/document bodies appear in activity payloads.
