# Aimee `/v1` API Stability and Versioning Policy

- **Status:** Stable (`v1`)
- **Frozen lockfile:** [`docs/gen/v1-surface.lock`](gen/v1-surface.lock)
- **Enforcement gate:** `make -C src v1-stability-check` (`scripts/check-v1-stability.py`)
- **Distributed validation harness:** `make -C src v1-distributed-test` (`src/tests/test_v1_distributed.py`)

## Stability Contract

The `/v1` HTTP surfaces declared in [`api/openapi-v1.yaml`](../api/openapi-v1.yaml) (KB public API)
and [`api/openapi-server-v1.yaml`](../api/openapi-server-v1.yaml) (Server API) are **stable**.

### Additive Changes (allowed within `v1`)

The following changes are backwards-compatible and permitted on `/v1` when accompanied by a lockfile
refresh (`python3 scripts/check-v1-stability.py --write`) and a changelog entry below:

- Adding a new endpoint or HTTP method.
- Adding a new optional query/header parameter or optional JSON request field.
- Adding a new field to a JSON response object.

### Breaking Changes (forbidden on `/v1` without a versioned event)

The following changes fail `v1-stability-check` and require a major version bump (e.g. `/v2`) or an
explicit deprecation window of at least two minor releases with dual-serving:

- Removing or renaming any `/v1` endpoint or HTTP method.
- Removing a documented `2xx` response code.
- Changing an existing parameter's location (`in`) or type.
- Making a previously optional parameter or request body/field required.

## Changelog

- **2027-01-01 (`v1` stability baseline):** Froze `docs/gen/v1-surface.lock` covering both
  `api/openapi-v1.yaml` and `api/openapi-server-v1.yaml`, added `v1-stability-check` CI gate and
  `v1-distributed-test` concurrent multi-client harness, and surfaced `/v1/corpus/pipeline/status`
  and `/v1/corpus/pipeline/drain` on `aimee-server`.
