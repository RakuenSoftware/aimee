# Optional context and panel engines

- **State:** rejected
- **Updated for current system:** 2026-12-11
- **Origin:** Excluded from the IR migration; removed code preserved on branch `proposal/deferred-execution-and-accounting` at commit `3fcaea26f8a0ef8f8878ded2b811e79d2ab9c657`.

## Context

The former context-engine registry and delegates panel-provider facade had no registered alternative
implementation and no shipping facade caller. Both abstractions and their exclusive tests were
removed during IR migration cleanup. Direct canonical compaction (`src/modules/ir/`,
`server-go/modules/economizer/`) and active ensemble/delegate execution
(`server-go/modules/delegates/`, `server-go/modules/roundtable/`) remain in place.

## Reintroduction criteria

Reintroduce an optional context-engine or panel-engine extension point only when all of the
following exist:

1. **Concrete second implementation:** An actual second production implementation (not a test-only
   stub or speculative interface) with a clear behavioral difference from the default path.
2. **Identified runtime owner and consumer:** Explicit module ownership in
   `src/modules/process-contracts.json` (following Module Doctrine, under `server-go/modules/`),
   explicit runtime registration, and at least one shipping caller.
3. **Explicit result ownership and canonical IR:** Clear ownership of persisted state and results,
   with all model requests and responses remaining in canonical IR (`src/modules/ir/`).
4. **End-to-end integration coverage:** Integration tests exercising the registered alternative
   implementation through the real runtime path (plus `scripts/check_ir_bypass.py` compliance).

## Rejection note (2027-01-01)

- **State:** rejected
- **Reason:** Explicitly requires a concrete second production implementation before reintroducing extension points; none exists.
