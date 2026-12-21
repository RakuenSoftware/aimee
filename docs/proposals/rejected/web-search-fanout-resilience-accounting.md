# Design brief: multi-engine fanout, circuit-breaking, provenance, accounting

- **State:** rejected
- **Updated for current system:** 2026-12-11
- **Related archived map:** [`web-retrieval-capability-map.md`](../done/web-retrieval-capability-map.md)

## Rejection rationale (2026-12-11)

This decision brief is **already implemented and shipped** in the current codebase:

- Commit `b46d6e3bb` ("feat(web): multi-engine fanout with URL dedup, engine breaker, provenance, accounting") resolved and implemented the brief's decisions across the web-search pipeline:
  - **D0 (fusion default and caller escape):** `src/modules/tools/agent_tools_dispatch.c:1412-1421` exposes `fetch_pages` and invokes `web_search_ex`, with default controlled by `config_search_fetch_pages()` in `src/server/web_search.c:770-772`.
  - **D1 (multi-engine fanout):** `src/server/web_search.c:775-809` parses `config_search_backends()` and fans out across configured engines.
  - **D2 & D3 (index-keyed RRF fusion and conservative URL normalization):** implemented in `src/server/web_search_fuse.c` (`web_search_fuse`) and canonical URL normalization in `server-go/modules/aimee/families/runtime_caches.go`.
  - **D4 (process-local circuit breaker counting empty results as failure):** implemented in `src/server/web_search_breaker.c` (`web_search_breaker_allow`, `web_search_breaker_report`) and wired at `src/server/web_search.c:794-801`.
  - **D5 (source URL provenance in extract blocks):** `web_extract_spans` (`src/headers/web_extract.h:24`, `src/server/web_search.c:642`) accepts and emits the source URL and cache age.
  - **D6 (accounting):** shipped with the same feature commit.

No open decision brief items remain.

## Original context and summary

- **Original state:** PENDING decision brief covering items 3–6 of [`web-retrieval-capability-map.md`](../done/web-retrieval-capability-map.md) (after items 1–2 merged in #1830).
- **Decisions proposed and shipped:** Default-on search→extract fusion with `fetch_pages` opt-out (D0), `search.backends` fanout list with unconditional URL dedup (D1), first-seen index RRF IDs (D2), conservative URL normalization matching cache canonicalization (D3), process-local consecutive-failure circuit breaker treating empty results as failure (D4), source URL in extract block headers (D5), and observed-quantity accounting without speculative dollar claims (D6).
