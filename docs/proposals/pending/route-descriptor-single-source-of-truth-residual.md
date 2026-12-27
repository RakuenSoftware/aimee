# Route descriptor single source: residual work

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Archived parent:** [`route-descriptor-single-source-of-truth.md`](../done/route-descriptor-single-source-of-truth.md)

## Delivered baseline

- `scripts/gen-v1-route-descriptor.py` extracts `docs/gen/v1-route-descriptor.json` from `g_v1_routes[]` in `src/server/server_http_routes.c`, guarded by `docs-gen-check` in `make lint`.
- The thin client no longer carries a generated static route table: it fetches the live `/v1` route map at runtime from `GET /v1/cli/manifest` (`src/cli/cli_v1_routes_d.c`, `src/server/http/server_http_config_routes.c`). `scripts/gen-cli-v1-routes.py` now acts as an extractor for `scripts/check-cli-v1-routes.py` against `docs/gen/v1-route-descriptor.json`.
- `scripts/check-v1-route-order.py` validates route ordering invariants.

## Current gaps and remaining work

`docs/gen/v1-route-descriptor.json` is still a **derived mirror** of the hand-maintained C array `g_v1_routes[]` in `src/server/server_http_routes.c` rather than the authoritative source of truth. Under the Module Doctrine (`docs/ARCHITECTURE.md`), HTTP `/v1` remains one of C's four permanent responsibilities, so inverting the route table onto a canonical descriptor remains directly relevant:

- **Invert the server route table:** Make a checked-in canonical route descriptor the single source of truth and generate the C `g_v1_routes[]` table (and optional-module compile guards) from it rather than parsing `src/server/server_http_routes.c` with regexes.
- **Generate the OpenAPI skeleton & validate schemas:** Generate the `/v1` path/verb/auth skeleton in `api/` (`api/openapi-server-v1.yaml` and KB OpenAPI specs) from the same descriptor and validate request/response schema references.
- **Table-drive CLI dispatch & printer metadata:** Keep `GET /v1/cli/manifest` and CLI dispatch/printer metadata aligned with the canonical descriptor (coordinated with [`server-driven-thin-client.md`](server-driven-thin-client.md) and [`served-argspec-residual.md`](served-argspec-residual.md)).
- **Explicit compatibility aliases:** Represent renamed or legacy route aliases explicitly as alias records on their canonical route (with deprecation/removal metadata) instead of duplicate route declarations that can confuse preferred-path selection.
- **Comprehensive drift checks:** Extend `make lint` to check methods, normalized paths, auth/capability flags (`caps`), stability class, optional-module guards, OpenAPI coverage, and CLI exposure against the single descriptor.

## Acceptance criteria

- `src/server/server_http_routes.c` consumes a descriptor-generated `g_v1_routes[]` table; hand-editing a route without updating the canonical descriptor fails `make lint`.
- `api/` OpenAPI path/method/auth definitions are generated or mechanically verified against the canonical route descriptor with zero drift (`scripts/check-api-conformance.py`, `scripts/check-api-conformance-server.py`).
- Every compatibility alias is declared explicitly as an alias of a canonical route rather than a separate duplicate row, and `GET /v1/cli/manifest` never advertises a deprecated alias ahead of its canonical path.
- `scripts/check-v1-route-order.py` and `scripts/check-cli-v1-routes.py` pass against the inverted descriptor pipeline.
