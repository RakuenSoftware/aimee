# Context paging: remaining producers, measurements and integrations

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Consolidated — 2026-10-08:** residual work from this proposal, `context-paging-s2-s5.md` and `compaction-quality-baseline.md`.

## Completed slices

Record-based compaction (S1), persistent fold page tables (S2c), exact-coordinate recall (S2d), and recall precision (S5a) are implemented. See [the archived implementation and dated amendments](../done/context-paging-s2-s5.md). Continuous fold machinery also exists and remains default-off; this proposal does not treat it as unbuilt.

Under the current Module Doctrine, context reduction, fold state, and economizer telemetry belong to the Go `economizer` module (`server-go/modules/economizer/`) and Go `memory` (`server-go/modules/memory/`), communicating over the event bus; C retains only host transport, bus framing, and thin-client/agent edge adapters. Historical C source filenames and line numbers from earlier drafts are retired.

## Pending scope, in dependency order

1. **S2a task-rail producer:** Declare a real plan/task-rail producer at the agent/turn seam (owned in Go `aimee`/`economizer` over the bus), measure actual plan updates on live sessions, and only then persist them. Persisting an empty recorder with zero production callers is not acceptable.
2. **S2b episode-seal producer:** Derive file inventory from exact closet `PATH` coordinates and conclusions from register-tagged verdicts at the fold boundary; verify real production emission before persisting to durable storage via Go `postgres` / `memory`.
3. **S3 paired fold-vs-compactor evaluation:** Extend `benchmarks/compaction-quality` to compare fold views against compactor summaries on exact-coordinate retention, recall precision, and realized prompt-cache read/write tokens across real multi-turn sequences. Measure before enabling continuous fold by default. Reuse the reducer's stateful per-conversation boundary; the retired stateless `context_engine` ABI cannot preserve fold state.
4. **S5b reproducible rounds-to-resume baseline:** Publish a frozen, reproducible baseline using pinned transcripts with exact file paths, error messages, decisions, and constraints; exercise random eviction, topic return, and process restarts with paired prompt/model/budget identities; report failure counts, latency, and token cost, measuring useful recovered information rather than plausible summaries.
5. **S0 / S4 gated client & provider investigations:** Investigate client-side compaction and a usage-cause signal (S0) only if measurements show they are required. Anthropic/session-key gateway integration and conditional continuous-fold rollout (S4) remain separately gated on real client behavior and paired measurements.

## Acceptance criteria

- Eviction conserves exact source coordinates (`PATH`, line ranges, error spans) or emits an explicit inability/omission diagnostic; recall reconstructs the requested span rather than a paraphrase.
- S2a and S2b producer events are emitted by real production callers, scoped to the admitted session/workspace, and persisted through the Go `postgres` / `memory` bus boundary without direct C SQL access.
- A powered paired comparison in `benchmarks/compaction-quality` demonstrates noninferiority on coordinate retention and recall precision plus acceptable realized prompt-cache hit/write behavior before any default-on rollout, with a documented rollback switch.
- No claims that users cannot notice a fold boundary or that client-side compactors are replaced until measured directly on those clients.
