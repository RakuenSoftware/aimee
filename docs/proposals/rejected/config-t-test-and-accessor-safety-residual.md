# `legacy_config_record` test migration and accessor-safety residual

- **State:** rejected
- **Archived parent:** [`config-t-encapsulation.md`](../done/config-t-encapsulation.md)
- **Rejected:** 2026-12-11

## Rejection rationale (2026-12-11)

This residual is completely retired and superseded by the extraction of configuration ownership into the standalone pure-Go module `github.com/RakuenSoftware/aimee-module-config` (pinned in `server-go/go.mod`, serving principal `2` / event `4609` via `src/modules/config/eventcontract/operations.json`, documented in `docs/modules/config.md`):

- **Zero native C config records remain:** Neither `legacy_config_record` nor `legacy_config_read` exists in C production or test code (only explanatory historical comments and a standalone fuzz seed struct in `src/tests/fuzz_corpus/seed.c` mention those names).
- **Native config implementation deleted and gated:** `src/modules/config/` contains zero `.c`/`.h` files, and `scripts/check-config-module-boundary.py` runs in lint to forbid both retired tokens and any native C config parser or local Go config copy.
- **Typed caller contracts in place:** C callers access effective configuration solely through `src/config_client.c`, `src/config_client_contract.c`, and `src/config_client_accessors_{0..7}.c` over the event bus; Go callers use `server-go/config/`. Whole-struct/borrowed-pointer escapes are structurally impossible.
- **Validation semantics handled in Go:** Unknown keys are preserved on disk and rejected at mutation boundaries while invalid known-key shapes fail readiness in `aimee-module-config`. Remaining flat-scalar descriptor work is tracked in [`config-field-descriptor-save-residual.md`](../pending/config-field-descriptor-save-residual.md), and cross-language env-override inventory work is tracked in [`config-authority-surface-residual.md`](../pending/config-authority-surface-residual.md).

## Original summary

This residual tracked removing remaining test-owned `legacy_config_record` construction and direct `legacy_config_read` calls outside the config module, auditing empty-vs-unset string accessors, eliminating whole-struct/borrowed-pointer hazards, and separating tolerated unknown keys from invalid known-key shapes before making strict runtime validation fatal.
