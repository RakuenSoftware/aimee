# The corpus pipeline has no driver

- **State:** pending
- **Date:** 2026-08-02
- **Updated for current system:** 2026-12-11

## Problem

`aimee kb docs push <file>` uploads document bytes and seeds a `pending` row in `corpus_processing_jobs` (`stage='ingested'`), but nothing automatically drains that queue:

- `kb_store_corpus_pipeline_drain()` in `src/modules/kb/c/corpus_jobs.c` has only two production callers: `POST /v1/corpus/pipeline/drain` in `src/kb/http/kb_http.c` and its CLI client `kb_client_corpus_pipeline_drain_json()` in `src/cmd_kb.c` (via `src/modules/kb_client/kb_client.c`).
- No background worker or timer invokes `kb_store_corpus_pipeline_drain()`. The curator drain loop (`src/modules/kb-synthesis/`) processes `kb_async_jobs`, not the 14-stage `corpus_processing_jobs` state machine.
- In addition, `src/server/server_http_routes.c` exposes neither `GET /v1/corpus/pipeline/status` nor `POST /v1/corpus/pipeline/drain`. In a Server-to-KB deployment, a thin client talking to `aimee-server` cannot reach the KB corpus pipeline routes at all.

As a result, pushed documents remain permanently stuck at `stage='ingested', stage_status='pending'` with `chunks: 0` unless an operator manually calls the KB HTTP endpoint directly.

## Why automatic driving requires an explicit policy decision

The 14-stage corpus pipeline includes LLM-backed stages (`summarized`, `questions_generated`, `entities_extracted`, `claims_extracted`, `relationships_mapped`, `conflicts_detected`, `gaps_detected`). In the current architecture:

- Synthesis (`kb-synthesis`, `SYNTHESIS_ENDPOINT`) is **optional and default-off** (see [`docs/modules/kb-synthesis.md`](../../modules/kb-synthesis.md) and [`docs/SYNTHESIS_MODELS.md`](../../SYNTHESIS_MODELS.md)).
- Enabling an unbounded automatic drain on every deployment would either fail noisily when synthesis is unconfigured or saturate a single-slot CPU `aimee-llm-e2b`/`e4b` sidecar on upgrade.

## Options

1. **Surface the pipeline routes through `aimee-server` (minimum fix, independent of auto-drain).** Proxy `GET /v1/corpus/pipeline/status` and `POST /v1/corpus/pipeline/drain` through `src/server/server_http_routes.c` with explicit capability/write-tier authorization so `aimee kb pipeline status|drain` works honestly in standard Server-to-KB deployments.
2. **Add an opt-in bounded driver.** Drive deterministic stages (chunking, lexical/vector indexing) automatically on ingest, and gate LLM-backed corpus stages behind an explicit default-off configuration key (e.g. `kb.corpus.pipeline.auto_drain`) that respects `SYNTHESIS_ENDPOINT` readiness and bounded per-cycle batch limits.
3. **Retire `corpus_processing_jobs` seeding from `kb docs push`.** If the 14-stage corpus conductor is superseded by the unified ingest/curator queue (`kb_async_jobs`), stop seeding `corpus_processing_jobs` on push, route pushed documents into the active searchable/curator path, and deprecate the unused routes cleanly.

Option 1 (or Option 3's explicit retirement) is required regardless: shipping a CLI subcommand and seeding a durable queue that can never advance from a normal client is a user-visible defect.

## Ownership and Module Doctrine alignment

- **Transport & routes:** C HTTP surfaces (`src/server/server_http_routes.c`, `src/kb/http/kb_http.c`) own authenticated `/v1` request framing and capability enforcement only.
- **Storage:** All `corpus_processing_jobs` and `corpus_stage_events` SQL executes through `server-go/modules/postgres` sessions (the retired DB2 provider is gone).
- **Scheduling & synthesis policy:** Any new background driver policy, batch limits, and synthesis-readiness gating belong in Go (`server-go/modules/kb` / `server-go/modules/kb-synthesis`) rather than adding new C scheduler threads.

## Acceptance criteria

- An explicit architectural decision is recorded choosing between Option 2 (opt-in bounded driver + Server route surfacing) and Option 3 (retire `corpus_processing_jobs` seeding in favor of the active ingest/curator queue).
- **If Option 1 + 2:**
  - `GET /v1/corpus/pipeline/status` and `POST /v1/corpus/pipeline/drain` are surfaced via `aimee-server` with proper read/write-tier authorization and tested end-to-end.
  - `aimee kb docs push <file>` advances deterministic chunk/index stages without manual `curl`, while LLM-backed stages remain cleanly idle when `SYNTHESIS_ENDPOINT` is unset or `kb.corpus.pipeline.auto_drain` is off.
  - Enabling `kb.corpus.pipeline.auto_drain` drains queued documents within configured batch/concurrency bounds without saturating a single-slot synthesis sidecar.
- **If Option 3:**
  - `aimee kb docs push <file>` populates the active searchable/curator pipeline directly, `corpus_processing_jobs` is no longer seeded with orphaned rows, and retired `/v1/corpus/pipeline/*` routes return `410 Gone`.
