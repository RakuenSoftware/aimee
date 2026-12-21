# Proposal: mirror-sync drops a client diff once the delta gets big enough

- **State:** rejected
- **Updated for current system:** 2026-12-11

## Rejection rationale (2026-12-11)

This bug report / investigation proposal is **already resolved and shipped** in the current codebase:

- Commit `137ff435d` ("workspace: ship a large client diff in chunks instead of losing it") implemented chunked working-tree diff shipping in `src/modules/workspace/cli_workspace_serve.c` (`rc_ship_client_diff` and `rc_ship_chunk`, chunking patches larger than `512 KiB` with a `transfer` ID, `seq`, and `final` envelope) and `src/cli_v1_routes_d.c` (`cli_v1_mirror_sync_chunked`).
- The server-side chunk reassembly in `src/server/server_runner_endpoints.c` (`handle_workspace_mirror_sync`) receives and reassembles those chunks, matching the exact diagnosis in the original proposal ("`rc_ship_client_diff` sends the patch whole and never sets `seq`/`final`").
- `cli_workspace_reverse_channel_sync` (`src/modules/workspace/cli_workspace_serve.c:850`) delegates to the chunked `rc_ship_client_diff`, so large unpushed deltas no longer fail with HTTP 0 or fall back to a clean HEAD checkout.

## Original context and summary

- **Original state:** OPEN (reproduced and bounded, not diagnosed).
- **Problem:** Six integration checks around `MCP Git` and the workspace mirror failed whenever the local branch carried a large unpushed delta (~130 KB across 19 source files). `cli_workspace_reverse_channel_sync` sent the full working-tree patch in one POST to `/v1/workspace/mirror-sync` without using `seq`/`final` chunking, causing HTTP 0 and leaving the server-side sandbox at a clean HEAD checkout.
- **Hypothesis confirmed and fixed:** Chunking the client diff in `rc_ship_client_diff` above a safe per-chunk byte threshold resolved the failure.
