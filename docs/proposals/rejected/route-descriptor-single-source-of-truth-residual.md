# Route descriptor single source: residual work

- **State:** rejected (2027-01-01; moved from `pending/` — cannot be finished in current repository/environment state).

**Archived parent:** [`route-descriptor-single-source-of-truth.md`](../done/route-descriptor-single-source-of-truth.md)

## Remaining deliverables

- Generate or table-drive CLI printers and dispatch metadata from the descriptor.
- Invert the server route table to consume the same authoritative records.
- Generate the OpenAPI skeleton and validate request/response shape links.
- Add drift checks for methods, paths, auth, stability, and CLI exposure.
- Preserve compatibility aliases explicitly rather than through duplicate declarations.

## Rejection rationale (2027-01-01)

Requires inverting `src/server/server_http_routes.c`, CLI printers/dispatchers, and OpenAPI generation to consume `docs/gen/v1-route-descriptor.json` as code-generation authority across all 415 routes.
