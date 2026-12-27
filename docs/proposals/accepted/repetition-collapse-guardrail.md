# Proposal: Streaming repetition-collapse guardrail + per-backend temperature calibration

- **State:** accepted
- **Updated for current system:** 2026-12-11
- **Author:** JBailes
- **Charter roles:** Detect-Cluster, Constrain-Verify / Enforce, Calibrate / Evaluate-Optimize, Gate-Promote

## Thesis

Small reasoning models served through the gateway exhibit a reproducible failure mode: mid-generation they fall into a **degenerate repetition collapse**. They emit a short span ("Wait, let me reconsider…", "So the answer is", or a line of scratch arithmetic) and re-emit it near-verbatim until `max_tokens` is exhausted. Because the relay streams deltas directly to the caller, the client watches a wall of repeated text while burning the full output budget. On delegate turns and roundtable panels this is worse than a clean error: it is an expensive failure that looks like progress.

The failure has three compounding causes:

1. **Over-frequent discourse tokens under uncertainty.** Under hard reasoning steps, the next-token distribution collapses onto common hedge/restart tokens ("Wait", "Alternatively", "So").
2. **Self-reinforcement through context.** Once a span appears twice, attention over the repeats drives the probability of emitting it again toward 1.0. Semantic repetition (same idea, reworded) often precedes verbatim repetition.
3. **Low-temperature decoding locks in the ratchet.** Stable reasoning favors low temperature, which traps greedy-ish sampling inside the reinforced loop.

**Structural insight:** the loop is decided at one boundary — the **first token of the first repeat**. Detecting collapse online at that boundary and intervening deterministically turns an offline model-quality defect into a bounded runtime guardrail without retraining or logit access.

## Goal

For any generation served through Aimee (delegate turns, roundtable panels, `/v1/messages`, `/v1/responses`, `/v1/chat/completions`, and `runtime-web` chat), when a model enters repetition collapse:

1. **Detect early:** unambiguously at the verbatim periodicity stage (v1), with a gated near-verbatim/semantic rung later, before `max_tokens` is wasted.
2. **Intervene deterministically:** stop the doomed continuation using a bounded holdback buffer — either truncating at the coherent prefix with a pinned standard stop reason (`truncate`, v1 default) or resuming the same turn with escalated standard sampling parameters (`resample`, later gated rung).
3. **Record and calibrate:** emit bounded `collapse_event` audit/telemetry records over the event bus so `learning` / `providers` can surface per-backend collapse rates and gated default-temperature recommendations.

Fail-open, budget-bounded, default-off, and promotion-gated.

## Current codebase grounding and Module Doctrine ownership

Under the Module Doctrine ([`docs/ARCHITECTURE.md`](../../ARCHITECTURE.md)), C owns only the event bus, external network/HTTP/MCP framing, and audit tap; **all policy, detection state, intervention decisions, and calibration logic belong in Go modules under `server-go/modules/`**.

What already exists in the current system:

- **Canonical IR and streaming translation (`ir` + `translation`):**
  - Provider-neutral blocks, deltas, and stop reasons live in `src/modules/ir/aimee_ir.c` (`src/modules/ir/include/aimee/ir/aimee_ir.h`), which strictly separates `AIMEE_BLK_TEXT` from `AIMEE_BLK_THINKING`.
  - Streaming delta conversion lives in `src/modules/translation/aimee_ir_stream.c` (`src/modules/translation/include/aimee/translation/aimee_ir_stream.h`), converting OpenAI Chat chunks and Bedrock ConverseStream events into `aimee_delta_t` and emitting Anthropic stream events.
  - The live HTTP/SSE relay currently runs in `src/server/aimee_ir_serve.c` and `src/server/providers/anthropic_http.c` (with legacy `anthropic_stream_feed_openai` tracked for retirement in [`ir-sole-path-residual.md`](../pending/ir-sole-path-residual.md)).
- **Go `response-composition` (`server-go/modules/response-composition/`):**
  - Currently owns the live bus-backed deduplication-key stage (`docs/modules/response-composition.md`), with broader response finalization explicitly marked as the next relocation boundary.
  - **Target owner for repetition-collapse detection and intervention policy:** add a bounded Go stage in `server-go/modules/response-composition/` (or a dedicated stateful stream-guardrail stage invoked over the event bus) that holds the per-turn rolling detector window, structural-repeat allowlist, sentence-boundary segmenter, and `observe` / `truncate` / `resample` decision logic.
  - The C relay (`src/server/aimee_ir_serve.c`, `src/server/providers/anthropic_http.c`) remains a **mechanical transport adapter**: it holds the bounded `H`-byte wire holdback buffer, forwards `AIMEE_DELTA_BLOCK_DELTA` text/thinking chunks over the bus to `response-composition`, applies the returned `flush` / `truncate` / `resample` directive, and emits the pinned wire stop reason and `x-aimee-stop-detail: repetition_collapse` header.
- **Go `config`, `providers`, `learning`, `audit`, and `observability`:**
  - Thresholds, modes, holdback size, and per-block-kind acting rules are declared in the Go config store (`docs/modules/config.md`) and exposed only when wired to live consumers.
  - Per-backend model definitions and default sampling metadata live in `server-go/modules/providers/` (`docs/modules/providers.md`); outbound provider calls for `resample` follow the governed `egress` / provider-driver path.
  - Collapse-rate aggregation and gated temperature recommendations belong in `server-go/modules/learning/` (consuming audited outcomes) and surface through `server-go/modules/observability/` (content-free metrics/counters) and the event-bus WORM audit path (`docs/modules/audit.md`).

Nothing in the current tree implements repetition-collapse detection, holdback truncation, or collapse-driven temperature calibration.

## §1 The streaming collapse detector (Go `response-composition`)

A pure, deterministic state machine per turn fed each `AIMEE_DELTA_BLOCK_DELTA` (`text` or `thinking`), holding a fixed-size ring window (a few KB, never the full generation). It returns a `collapse_signal` with severity and the byte offset of the **loop-start boundary** (the first token of the first repeat).

Detection ships in two rungs; **v1 implements only Rung 1**:

- **Rung 1 — Verbatim periodicity (v1, high confidence):** A trailing span of length ≥ `M` bytes (default 60) that repeats ≥ `N` times (default 4) back-to-back.
- **Rung 2 — Near-verbatim / semantic repeat (later, gated):** Normalized window (collapsed whitespace, casefolded, stripped trailing punctuation) detecting low-edit-distance repeats. Disabled until it clears the precision bar in §4 on the checked-in legitimate-repeat corpus.
- **Boundary refinement:** On a hit, walk back to the first offset where the periodic span begins.

Complexity is strictly `O(window)` per delta with a fixed window size so worst-case cost is constant regardless of generation length. Structural-repeat suppression allowlists legitimate repeating structures (markdown tables, enumerated lists, ASCII art, repeated code boilerplate, JSON arrays, fenced code blocks).

## §2 Decode-time intervention with an honest streaming model

On a live SSE relay, bytes already flushed to the client cannot be retracted. The C relay adapter maintains a **bounded holdback buffer** of `H` bytes (default a few hundred bytes / ~2 sentences) before flushing text to the wire:

- **Loop-start inside the holdback (common case):** Flush the coherent prefix up to the last sentence boundary (terminal `.!?` / newline / list-or-fence delimiter) preceding loop-start, discard the looping tail, and close the turn.
- **Loop-start older than the holdback (long low-severity ramp):** Flush held-back bytes up to the last sentence boundary still in the holdback (or nothing if none exists) and stop all future deltas. Strictly budget-reducing, never retroactive.
- **No sentence boundary in range:** Flush nothing further and close immediately.

### Intervention modes

- **`observe` (shadow, v1 initial rollout):** Detect and emit `collapse_event` (with counterfactual tokens-saved baseline), while forwarding the stream byte-for-byte unchanged (holdback still applies to measure latency).
- **`truncate` (v1 default acting mode):** Apply the holdback cut above and close the turn with a **pinned, standard stop reason** (never a non-standard wire enum):

| Truncation site | Anthropic Messages | OpenAI Chat / Responses |
| --- | --- | --- |
| Visible answer block (`AIMEE_BLK_TEXT`) | `max_tokens` | `length` |
| Thinking block (`AIMEE_BLK_THINKING`) after visible text started | `end_turn` | `stop` |
| Thinking block before any visible answer block started | `max_tokens` | `length` |

  Collapse cause is exposed solely via Aimee-owned channels: an event-bus WORM `collapse_event`, a response-metadata field, and the `x-aimee-stop-detail: repetition_collapse` HTTP header.

- **`resample` (later gated rung):** Re-request the remainder from the coherent prefix using **only standard provider-neutral sampling parameters** (`temperature`, `repetition_penalty`/presence-penalty and `min_p` where supported by the backend, plus the detected loop-start span in `stop`/`stop_sequences`). Resample tokens count strictly against the caller's remaining `max_tokens` budget (prefix re-processing input-token cost is documented up front when native continuation is unavailable). Bounded to at most `K` retries (default 1–2) and a hard extra-token cap inside remaining budget, then falls through to `truncate`.

**Fail-open guarantee:** Any detector, bus, holdback, or intervention error flushes the holdback unchanged, logs a bounded diagnostic, and never fails the turn.

## §3 Per-backend temperature calibration

Every served turn emits a compact, content-free `collapse_event` to the event-bus audit/observability path containing: backend/model ID, registration ID, requested temperature, prompt class, context length bucket, whether collapse fired, block kind (`text` vs `thinking`), severity, mode acted, and **counterfactual tokens-saved**:

- `tokens_saved = (looping tokens dropped from holdback) + (post-detection looping tail)`.
- In `observe` mode, the second term is directly measured; in acting modes, only the dropped holdback is exact while the prevented tail is labeled as an estimate derived from observe-mode distributions. Only observe-mode measurements feed the temperature fit.

Over sufficient observations, `learning` fits collapse-rate vs. temperature per backend **stratified by prompt class and context length**, surfacing a recommended default serving temperature for `providers`. Adoption is strictly gated (shadow → canary → default) and never silently auto-flipped.

## §4 Safety, precision, and numeric promotion gates

- **Ground-truth labeling pipeline:** Precision is measured via (1) a checked-in corpus of legitimate repeats (tables, lists, code, JSON, prose) and (2) sampled live `observe`-mode detections scored by an LLM-judge with human spot review.
- **Per-block-kind acting thresholds:** Separate configurable thresholds for `AIMEE_BLK_THINKING` (lower risk) and `AIMEE_BLK_TEXT` (higher stakes).
- **Promotion ladder (all default-off until cleared):**
  - **Shadow (`observe`, verbatim):** Precision ≥ 0.98 on checked-in corpus **and** ≥ 0.95 (lower CI bound) on sampled live detections; counterfactual tokens-saved > 0; per-delta p99 latency within microbenchmark budget.
  - **Canary (`truncate`, verbatim):** Fixed window capped at **500 acted turns or 7 days** (whichever comes first) with a minimum of **200 acted turns**: (a) precision ≥ 0.95 (lower CI bound), (b) deterministic coherent-prefix preservation ≥ 0.99, and (c) **zero** confirmed false truncations of legitimate output.
  - **Default (`truncate`, verbatim):** Canary metrics sustained across a second window of the same size.
  - **Semantic rung and `resample`:** Each independently completes the same shadow → canary → default ladder.

## Non-goals

- No provider sampler internals or token-logit access.
- No retracting bytes already sent beyond the bounded holdback window.
- No non-standard `stop_reason` wire enum values.
- No retraining, fine-tuning, or shipping model weights (recorded `collapse_event` boundaries may seed a separate offline training proposal later).
- No silent auto-adoption of calibrated default temperatures.
- No general output-quality / "slop" / correctness filtering.

## Acceptance criteria

1. **Go detector & corpus:** Pure, re-entrant verbatim-collapse detector implemented in `server-go/modules/response-composition/` with unit tests covering verbatim loops (fires) and a checked-in legitimate-repeat corpus of tables, lists, code, and JSON (precision ≥ 0.98). Semantic rung scaffolded behind a disabled flag.
2. **Bounded latency:** Go benchmark asserts worst-case (full window) per-delta detection cost is O(window), independent of total generation length, with p99 well under 1 ms.
3. **Relay & `observe` parity:** Bounded holdback buffer and bus call wired into the IR streaming relay (`src/server/aimee_ir_serve.c` / `src/server/providers/anthropic_http.c`) behind a default-off Go config flag. Relay tests prove `observe` mode forwards the stream byte-for-byte unchanged while emitting `collapse_event` metadata (including counterfactual tokens-saved) to the event-bus audit path without leaking prompt/response text.
4. **`truncate` & `resample` contracts:** `truncate` handles inside-holdback, older-than-holdback, and no-boundary cases, emits the pinned stop-reason mapping plus `x-aimee-stop-detail: repetition_collapse`, fails open on bus/module unavailability, and reduces served tokens on a synthetic looping backend. `resample` ships behind its own flag using only standard sampling parameters, strictly within remaining `max_tokens` and `K`/extra-token bounds.
5. **Config & docs:** All thresholds, mode, holdback size, per-block-kind acting thresholds, and `resample` bounds are owned by Go `config`, validated, and reflected in generated configuration docs.
6. **Observability & calibration:** Content-free per-backend collapse-rate and tokens-saved metrics are exported via `server-go/modules/observability/` and stratified by prompt class/context length; a documented, gated default-temperature recommendation path is wired without auto-enabling.
7. **Promotion gate & labeling:** Numeric shadow → canary → default thresholds and the corpus + sampled-live labeling pipeline are documented and exercised in CI/validation tests.
