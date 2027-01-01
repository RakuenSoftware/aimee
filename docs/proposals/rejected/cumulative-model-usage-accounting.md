# Proposal: cumulative model usage and reporting completeness

- **State:** rejected
- **Updated for current system:** 2026-12-11
- **Origin:** Removed from the IR/browser migration as separate work (see [`IR_MIGRATION_HANDOFF.md`](../../IR_MIGRATION_HANDOFF.md)); preserved at pre-removal commit `9d257322da116facd5c9590d531dbd781d633916` on branch `proposal/deferred-execution-and-accounting`.

## Problem

The IR migration branch introduced cumulative retry accounting and aggregate unknown-usage/completeness reporting across storage, API results, and UI views. Those changes alter accounting semantics rather than merely translating provider messages, so they were separated from the IR migration for independent design and schema review.

Regardless of whether this reporting proposal is accepted, canonical IR (`src/modules/ir/`) already preserves and must continue to preserve absent-versus-zero usage observations.

## Ownership and Module Doctrine alignment

- **`src/modules/ir/`:** owns canonical per-response usage observations (preserving absent vs zero fields without inventing estimates).
- **`server-go/modules/aimee/` (`aimee-telemetry`, `aimee-sessions`) & `server-go/modules/economizer/` (`task-cost`):** own durable usage persistence and cost projection; this proposal must designate one accounting owner before modifying SQL schemas, DTOs, or dashboards.
- **`server-go/modules/runtime-web/` & frontend:** render declared completeness/accounting DTOs without recomputing provider-specific usage totals.

## Deliverables

1. **Accounting semantics specification:** Define how known usage from failed/retried attempts combines with a final response, which calls count as unknown/incomplete, and how missing usage affects cost totals and rollups.
2. **Single accounting owner & backwards-compatible contract:** Designate one runtime owner for cumulative usage aggregation and define backwards-compatible SQL migrations, bus DTOs, and `/v1` API fields before changing storage or UI dashboards.
3. **Explicit schema & rollout plan:** Provide a migration and rollout plan compatible with existing `aimee` store migrations (no checksum waivers or destructive history changes).

## Acceptance criteria

- Canonical IR continues to distinguish absent vs zero usage across all supported providers.
- Dedicated accounting tests verify retry accumulation, partial/unknown usage flagging, cost-total bounds, and backwards compatibility for historical sessions without completeness metadata.
- Earlier tests from commit `9d257322da116facd5c9590d531dbd781d633916` do not qualify a future revised patch; this work is not a prerequisite for the IR migration.

## Rejection note (2027-01-01)

- **State:** rejected
- **Reason:** Explicitly requires repository-owner designation of a single accounting owner before modifying SQL schemas, bus DTOs, or UI dashboards.
