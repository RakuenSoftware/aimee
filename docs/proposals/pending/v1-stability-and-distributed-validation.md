# Proposal: v1 API stability contract and distributed-mode validation

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Related:** [`mtls-transport-rollout-evidence.md`](mtls-transport-rollout-evidence.md), [`per-user-remote-writes-deployment-validation.md`](per-user-remote-writes-deployment-validation.md), [`per-user-content-scope-visibility.md`](per-user-content-scope-visibility.md).
- **Charter roles:** Constrain-Verify / Gate-Promote.

## Problem and current codebase baseline

The `/v1` HTTP surface is documented in `api/openapi-v1.yaml` and `docs/gen/api-v1.md`, and individual conformance checks exist (`api-conformance-check`, `server-api-conformance-check`, `v1-method-coverage-check`, `cli-v1-routes-check`, `kb-v1-coverage-check`, `sdk-parity-check`). Meanwhile, Server and KB now run from the unified application image (`server-go/modules/server`, `server-go/modules/kb`, `server-go/modules/postgres`), and `tests/e2e/deployment-matrix.py` exercises deployment topologies.

However, two closeout gates remain absent from the repository (verified against `src/Makefile`, `CMakeLists.txt`, `.github/workflows/`, and `docs/gen/`):

1. **No frozen v1 surface lock or breaking-change CI gate.** Neither `docs/gen/v1-surface.lock` nor a `v1-stability-check` target/CI job exists. Breaking changes to `/v1` routes, methods, or request/response schemas are not mechanically blocked or forced through a versioned compatibility policy.
2. **No multi-client distributed-mode concurrency and isolation harness (`v1-distributed-test`).** There is no committed CI test that stands up a remote `aimee-kb` composition (with its own PostgreSQL and Vault) and drives ≥2 concurrent thin clients over authenticated mTLS `/v1` to assert end-to-end ingest → curate → retrieve, concurrent provenance integrity, and per-operator/per-project scope isolation.

## Deliverables

### 1. Canonical v1 surface snapshot and CI stability gate

- Generate a canonical, sorted machine-checkable snapshot of the `/v1` contract (routes, HTTP methods, auth/capability metadata, and request/response schemas derived from `api/openapi-v1.yaml`) into `docs/gen/v1-surface.lock`.
- Add `v1-stability-check` (Make target + required CI job) that regenerates the snapshot and classifies diffs:
  - **Additive-only changes** (new route, new optional request/response field) pass with a required `v1.<n>` changelog/compatibility entry.
  - **Breaking changes** (route removal/rename, required field addition, field removal/type narrowing, status-code contract change) fail CI unless explicitly declared as a versioned breaking event.

### 2. Distributed-mode multi-client integration harness (`tests/e2e/`)

- Add a CI-invocable `v1-distributed-test` harness (aligned with `tests/e2e/deployment-matrix.py`) that stands up an isolated `aimee-kb` service with its own PostgreSQL store and Vault, enrolls ≥2 distinct thin clients over mTLS, and runs concurrently:
  - Client A: authenticated `POST /v1/docs` + code-index scan + curation;
  - Client B: authenticated `POST /v1/search` + `/v1/code/*` + concurrent writes;
  - Server-to-KB typed `/v1` calls alongside direct thin-client calls.

### 3. Concurrency and isolation assertions

Encode explicit assertions inside `v1-distributed-test`:

- Two clients writing to the same project concurrently do not corrupt provenance, memory revisions, or WORM audit chain continuity.
- A client authorized for scope X receives zero rows from scope Y across search, document get/list, code-index lookup, and memory recall.
- The KB PostgreSQL connection pool (`server-go/modules/postgres`) does not wedge or leak transaction-local scope across pooled connections under concurrent ingest and query load.

### 4. Versioning policy and stability tag

Once Deliverables 1–3 pass in CI, publish the formal `/v1` stability and deprecation policy alongside `docs/gen/api-v1.md` (defining additive vs breaking rules, deprecation windows, and SDK compatibility guarantees).

## Non-goals

- Redesigning authentication, mTLS enrollment, or tenancy authorization (tracked in their own delivered/pending proposals).
- Adding new `/v1` product routes; this proposal freezes and validates the shipped `/v1` contract.

## Acceptance criteria

- `docs/gen/v1-surface.lock` is generated deterministically from `api/openapi-v1.yaml`; CI runs `v1-stability-check` and rejects a planted breaking change (e.g., removing a field or renaming a route) while permitting an additive optional field with a changelog entry.
- `v1-distributed-test` runs in CI against a live isolated `aimee-kb` + PostgreSQL stack with ≥2 concurrent mTLS thin clients, passes all provenance, pool-reuse, and cross-scope isolation assertions, and tears down cleanly without state leakage.
- `docs/gen/api-v1.md` (and adjacent versioning doc) documents the frozen v1 stability contract and deprecation window.
