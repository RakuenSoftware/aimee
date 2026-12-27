# P6 residual: native InvokeModel families and pricing

- **State:** pending
- **Updated for current system:** 2026-12-11

**Archived parent:** [`tiered-llm-p6-bedrock-and-breadth.md`](../done/tiered-llm-p6-bedrock-and-breadth.md)

## Current codebase state

- **Bedrock Converse/ConverseStream is shipped:** `src/modules/translation/aimee_backend_bedrock.c` and `src/modules/translation/aimee_ir_stream.c` implement canonical IR ↔ Bedrock Converse request/response and ConverseStream delta translation (`src/tests/test_aimee_backend_bedrock.c`, `src/tests/test_aimee_converse_stream.c`).
- **IAM policy generation exists:** `src/modules/providers/aws/bedrock_policy.c` emits least-privilege `bedrock:InvokeModel` and `bedrock:InvokeModelWithResponseStream` IAM actions (`src/tests/test_aws_auth.c`).
- **Provider catalog & cost-based routing exist in Go:** `server-go/modules/providers/` (`catalog.go`, `metadata.go`, `metadata_download.go`, `metadata_seed.go`) owns provider/model metadata and operator pricing overrides, and `server-go/modules/routing/` (`docs/modules/routing.md`, policy v2) already treats unknown/incomplete catalog prices as unknown rather than free.
- **Remaining gaps:**
  1. No native `InvokeModel` / `InvokeModelWithResponseStream` wire adapters exist in `src/modules/translation/` for Bedrock model families that require native `InvokeModel` payloads rather than Converse.
  2. Authoritative, refreshable pricing metadata coverage for Bedrock (including regional/cross-region inference profiles and InvokeModel families) and unknown-price fail-safe enforcement across all cost-tracking/budgeting paths are incomplete.
  3. No published parity matrix ties each claimed Bedrock model family to recorded fixture + live smoke evidence.

## Ownership and Module Doctrine alignment

- **`src/modules/translation/`** owns deterministic canonical IR ↔ native `InvokeModel` request, response, and streaming-event adapters (`aimee_request_t`, `aimee_response_t`, `aimee_delta_t`).
- **Go `providers` (`server-go/modules/providers/`)** owns authoritative catalog pricing metadata, refresh via `egress` (principal 32), staleness/provenance tracking, and unknown-price signaling.
- **Go `routing` (`server-go/modules/routing/`)** and **Go `economizer` (`server-go/modules/economizer/`)** consume declared pricing from `providers` and enforce unknown-price fail-safe behavior without duplicating pricing tables.
- **Go `egress` (`server-go/modules/egress/`)** owns governed outbound HTTP/SSE transport for catalog refreshes and Go-initiated probes.

## Remaining deliverables and acceptance criteria

1. **Native `InvokeModel` wire adapters:** Implement canonical IR request/response/stream adapters in `src/modules/translation/` for every supported non-Converse Bedrock model family, normalizing streaming deltas, tool use, thinking/reasoning blocks (where supported), token usage, stop reasons, and typed errors into `aimee/ir`.
2. **Authoritative refreshable pricing in Go `providers`:** Extend `server-go/modules/providers/` (`metadata.go`, `metadata_download.go`, `catalog.go`) with versioned, refreshable pricing metadata covering Bedrock Converse and InvokeModel families (including explicit region/profile handling), preserving operator overrides and failing safe on unknown prices (never defaulting to `$0` or silently bypassing budget gates).
3. **Recorded fixtures + live smoke tests:** Add deterministic recorded request/response/stream fixtures in `src/tests/` for every supported InvokeModel family plus an opt-in live Bedrock smoke script under `scripts/validation/providers/`.
4. **Published support matrix:** Publish a checked-in Bedrock family support matrix linked from `docs/modules/providers.md` and `docs/modules/translation.md`, removing or refusing any model family claim that lacks passing parity fixtures.
