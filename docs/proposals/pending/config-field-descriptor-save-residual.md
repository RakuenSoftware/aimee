# Go config field descriptors: editable flat-scalar save residual

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Archived parent:** [`config-field-descriptor-table.md`](../done/config-field-descriptor-table.md)
- **Corrective history:** Restored after the 2026-08-15 rejection audit (PR #2702). Previously targeted `server-go/internal/config`, which has since been extracted into the pinned external Go module `github.com/RakuenSoftware/aimee-module-config`.

## Current boundary

Configuration ownership now lives in the external pure-Go module `github.com/RakuenSoftware/aimee-module-config` (pinned in `server-go/go.mod`, principal `2`, event `4609`, operation catalog `src/modules/config/eventcontract/operations.json`, consumed in this repo via `server-go/config/` and `src/config_client*.c`). Native C config parsing and writing are retired (`scripts/check-config-module-boundary.py`).

Inside `github.com/RakuenSoftware/aimee-module-config` (`server-go/modules/config/store.go`), the generic `yaml.Node` persistence path (`Store.SetVersioned`) and embedded `metadata.json` / `defaults.json` already exist. However, the editable flat-scalar contract is still split across duplicated Go maps and validation branches in `store.go`:

- `policyDefaults`
- `configurableTypes`
- `configurableIntBounds`
- per-key switch branches in validation and projection filtering in `Store.Values`

Adding or modifying an editable flat scalar can still omit a default, type, numeric bound, special validator, or projection rule without a structural failure.

## Ownership and invariants

`github.com/RakuenSoftware/aimee-module-config` (`server-go/modules/config`) is the sole semantic owner for descriptor-defined fields; `server-go/config/` in this repository verifies the wire contract over event `4609`.

Load-bearing invariants:

1. **Fail-closed boundary:** Unknown, non-editable, or sensitive keys fail closed at `set-versioned` and never enter the `values` editable projection.
2. **Explicit default/absence semantics:** An absent key and an explicitly persisted default retain each key's recorded persistence policy; no blanket omission rule is imposed without an explicit compatibility decision.
3. **Lossless YAML preservation:** Successful writes preserve unrelated mappings, nested sections, comments (where `yaml.v3` preserves them), and secrets byte-for-byte at the value level.
4. **Validate before I/O:** Validation runs before any mode-`0600` temp file is created; invalid values and version/structural conflicts leave `aimee.yaml` and its version hash unchanged.
5. **Single metadata row:** A descriptor-owned key cannot also have an independent entry in `policyDefaults`, `configurableTypes`, `configurableIntBounds`, or a duplicate validation map.
6. **Deterministic & immutable:** The descriptor registry is built and validated once at package initialization and is immutable thereafter.

## Eligible scope

A field is eligible only when:

- it is a top-level or dotted scalar key exposed through the editable `values` projection;
- its value has a scalar kind directly supported by `Store.SetVersioned`;
- setting it requires no nested-object merge, cross-field derivation, or secret replacement; and
- it persists via the generic `yaml.Node` leaf update.

Structured/atomic operations (`trigger-rules`, `workspace-add`, `workspace-remove`, `apply-roundtable-preset`, `set-typed-facts`, `set-api-http-listener`, `set-model-concurrency`, `profile-create`) remain dedicated atomic operations in `src/modules/config/eventcontract/operations.json`. Cross-language env-override inventory remains in [`config-authority-surface-residual.md`](config-authority-surface-residual.md).

## Plan

1. **Freeze the eligibility inventory:** Add a checked-in inventory test in `aimee-module-config` covering every currently editable flat scalar (kind, default, absence vs explicit-default policy, bounds, named validator, JSON input shapes, and YAML output shape), explicitly listing custom atomic operations as excluded.
2. **Unify into one descriptor registry:** Replace `policyDefaults`, `configurableTypes`, and `configurableIntBounds` in `aimee-module-config/server-go/modules/config/store.go` with one authoritative descriptor table (reconciled with embedded `metadata.json` / `defaults.json`). Registry init rejects duplicate keys, unsupported kinds, mismatched defaults/bounds, editable sensitive fields, and omission policies without a default.
3. **Drive projection, validation, and `SetVersioned` from descriptors:** `Values`, `Value`, key validation, and `SetVersioned` leaf normalization all resolve the descriptor row; named field validators (such as the derived `autonomy.max_wall_secs` floor) attach directly to their owning descriptor row.
4. **Prove wire and consumer parity, then delete duplication:** Add unit tests in `aimee-module-config`, bump the pinned module version in `server-go/go.mod`, and extend `server-go/config/contract_test.go` and `src/config_client_contract.c` vectors to confirm round-trip parity over event `4609`.

## Acceptance criteria

- In `github.com/RakuenSoftware/aimee-module-config`:
  - `go test ./server-go/modules/config -run 'TestFieldDescriptorsCoverEditableFlatFields|TestFieldDescriptorValidation|TestDescriptorPersistenceCompatibility|TestDescriptorProjectionExcludesSensitiveAndUnknown|TestDescriptorWriterPreservesUnrelatedYAML'` passes.
  - `policyDefaults`, `configurableTypes`, and `configurableIntBounds` are removed in favor of the single descriptor registry.
- In this repository (with `server-go/go.mod` pinned to the updated release):
  - `cd server-go && go test ./config/...` passes, covering default, non-default, bounded-int, unknown-key, sensitive-key, and structural-conflict `set-versioned` vectors over event `4609`.
  - `scripts/check-config-module-boundary.py` remains green.
