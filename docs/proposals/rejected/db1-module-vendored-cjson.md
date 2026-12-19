# Proposal: how a module process gets cJSON

- **State:** rejected
- **Date:** 2026-08 (rejected 2026-12-11)

## Rejection rationale (2026-12-11)

Already decided and implemented, and the C storage modules that motivated it are now retired:

- The proposal itself recorded `State: DECIDED. The second option is implemented` (`c_build.vendor_sources` allowing a module descriptor to compile `src/vendor/cJSON.c` without duplicating or claiming ownership of it).
- Both the C DB1 module (`src/modules/db1`) and the C DB2 module (`src/modules/db2`) discussed in the proposal have since been deleted and replaced by pure-Go modules (`server-go/modules/aimee` and `server-go/modules/postgres`; see [`../done/one-postgres-store-module.md`](../done/one-postgres-store-module.md)).

## Preserved summary

Resolved how standalone C module binaries should link vendored `cJSON` without duplicating `src/vendor/cJSON.c` across module trees: added `c_build.vendor_sources` to the module descriptor and ownership/export scripts so C module builds could compile `src/vendor/cJSON.c` directly without claiming module ownership.
