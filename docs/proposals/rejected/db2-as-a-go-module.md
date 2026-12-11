# Proposal: put DB2 behind a module boundary, then port it to Go

- **State:** rejected
- **Date:** 2026-08-15 (rejected 2026-12-11)
- **Charter roles:** Constrain-Verify / Gate-Promote

## Rejection rationale (2026-12-11)

Retired and superseded by the single Go PostgreSQL provider architecture ([`../done/one-postgres-store-module.md`](../done/one-postgres-store-module.md), [`../../DB.md`](../../DB.md), [`../../modules/postgres.md`](../../modules/postgres.md), [`../../ARCHITECTURE.md`](../../ARCHITECTURE.md)):

- The two-step C `aimee-module-db2` (`src/modules/db2`, `KB_STORE`, principal `29`) and pure-Go `server-go/modules/db2` migration plan — as well as the `DB3` external vector-observer contract (`src/modules/db3`, events `0x80030001`–`0x80030005`) — have been retired and removed from the codebase.
- Both Server and KB now use the single Go `postgres` module (`server-go/modules/postgres`, principal `28`, events `11265`–`11267`) and shared caller contract `server-go/db`, with independent deployment databases and credentials (`AIMEE_STORE_URL` / `AIMEE_STORE_MIGRATION_URL`).
- Go `memory` calls `postgres` over the local bus (stage 2, event `11266`); remaining native KB knowledge algorithms under `src/modules/kb/c` use host-only PostgreSQL session capabilities (stage 3, event `11267`) and neither native host links libpq.
- Former principal `29` remains reserved and archived without transferring permissions (`docs/modules/postgres.md`).

## Preserved summary

Originally proposed a two-phase migration of the KB PostgreSQL store (`src/modules/kb/c`): (1) wrap the 141 C translation units behind a standalone `aimee-module-db2` process over an 8-family wire contract (plus an optional `db3` external vector-observer protocol, which was subsequently built and removed on 2026-08-26), and (2) port `aimee-module-db2` to pure Go under `server-go/modules/db2`. A 2026-09-19 TODO added at the top of the draft already pivoted toward retiring DB2 completely in favor of the unified PostgreSQL module.
