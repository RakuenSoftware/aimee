# Canonical IR session stream

- **State:** rejected
- **Updated for current system:** 2026-12-11
- **Authorized:** 2026-10-17 (project owner)
- **Implementation checkpoint:** 2026-10-20 (see [`IR_MIGRATION_HANDOFF.md`](../../IR_MIGRATION_HANDOFF.md))

## Invariant

A native model/harness protocol ends at its entry adapter. After that boundary, conversation
content is canonical typed IR. Provider-specific serialization is permitted only at egress.
Browser chat, delegates, model adapters, persistence, replay, and rendering share this contract.
A rendered terminal screen is not a model protocol and cannot supply canonical conversation data.

## Ownership

- **`src/modules/ir/`:** typed messages, blocks, deltas, harness control events, and their versioned serialization.
- **`src/modules/translation/`:** native protocol entry/egress adapters. Unknown content requires an explicit typed extension or conversion error; it must not silently disappear or become answer text.
- **Server sessions / `server-go/modules/aimee/`:** ordered durable event log, idempotent append, session/turn/message identity, replay cursors, authorization, and pending control requests.
- **Harness adapters (`src/server/`, `server-go/modules/delegates/`):** process lifecycle and permission response delivery. A model cannot resolve a permission request; only the authenticated operator and the original pending request can.
- **`server-go/modules/runtime-web/`:** authentication, authorization, request submission, and byte transport. It does not translate, reconstruct, persist, or interpret model output.
- **Frontend:** one canonical reducer, keyed by message and block identity. Tool results pair to uses by tool ID, not arrival position or tool name.

## Contract

The transport envelope carries schema version, session ID, monotonically ordered sequence,
producer event ID, turn ID, and actor. Message identity belongs to the canonical event. Sequence
values travel as decimal strings to avoid JavaScript integer precision loss. Session identity is
never embedded in a model delta.

Payloads are typed model deltas, whole IR messages, typed harness control events, or host execution
lifecycle events. Model `TURN_STOP` ends one response; it does not end the host execution. Messages
have roles. Tool results and cross-surface user messages are first-class messages. Permission
request/response events are harness-authored, never model blocks or inferred model approvals.
Provider resume handles are runtime metadata, not transcript identity or credentials.

Events commit before broadcast. A subscriber disconnect does not cancel execution. A replay cursor
resumes after the last committed sequence; browser storage is only a cache. Append retries reuse
producer event IDs; a conflicting retry is rejected. Multiple native observations of the same
interaction have one declared capture owner: model ingress or the harness, never both.

## Shipped baseline (verified on `testing`)

- Durable primary history/loading, model changes, and canonical compaction are active. Qualified Linux Codex/Claude execution uses original host model/tool sources, supervised effects, and closed credential-free SDK launch resources.
- Canonical C serialization/sink for messages, deltas, controls, and host execution lifecycle is implemented in `src/modules/ir/` and `src/modules/translation/`.
- Migrations 44 and 45 persist ordered canonical events before delivery (with transactional actor checks, bounded replay pages, exact decimal sequences, and cascading session erasure) and owner-checked, per-harness resume handles. Claude projects and Codex rollout files survive credential-home cleanup; credentials are materialized from Vault per run.
- `/v1/chat/stream` with `ir_version: 1` emits canonical envelopes; the authenticated session events route with `format=ir` replays the same log and follows new commits. `runtime-web` passes both through unchanged; Chat uses one reducer with ordered deduplication across POST and SSE.
- Browser Claude primaries run `claude -p --output-format stream-json --include-partial-messages`. Claude, Codex app-server, and incoming ACP entry adapters emit typed events before legacy consumers. API model responses publish typed lifecycle, messages, usage, and errors at entry.
- Native execution and simple completion no longer consume `parsed_response_t`; tool results are canonical blocks and persisted execution histories contain canonical messages rather than provider arrays.
- Responses SSE parsing is translation-owned and retains ordered completed items and encrypted reasoning when the terminal snapshot omits them. Anthropic signed/redacted thinking and URL/inline media survive canonical persistence and egress.
- Canonical compaction retains user/policy messages exactly and keeps whole tool cycles at cuts; `server-go/modules/economizer/` accepts canonical messages and emits canonical summary messages.
- Native adapter, process lifecycle, capture ordering/failure/cancellation, frontend replay, and PostgreSQL concurrency/ownership/cascade fixtures (under `AIMEE_TEST_PG_URL`) cover the integrated path. Sixteen actual-SDK API/OAuth journeys pass locally, including credential rotation and resume.

*(Historical note: PR #3030 contained a narrow repair of the old browser stream; its event-name additions are not the canonical design and are not to be copied into any adapter.)*

## Remaining migration boundaries

1. **Retire remaining legacy consumers:** Remove remaining compatibility wrappers, legacy ingress/driver/rescue consumers, and flat `agent_result_t` callers so the global invariant holds with no parallel legacy path.
2. **Unified delegate publication & log reconstruction:** Primary history writes canonical messages, but publication from every delegate worker and full reconstruction from the session log still need one session-owned path in `server-go/modules/aimee/`.
3. **Shared typed IR bus contract & remaining ingress transforms:** Finish cutting over the shared typed IR bus contract and remaining native ingress transforms.
4. **Interactive browser permission replies:** The browser displays typed harness controls but does not yet offer interactive permission replies (existing primary approval policy still applies).
5. **Legacy transcript boundary:** Historical pre-IR text remains in a labelled legacy section without inferred tools or reasoning; old text must never be claimed as reconstructed canonical IR.
6. **Qualification & deployment verification:** Additional root-UDS browser operator journeys require fresh CI qualification. Live subscription authentication, native resume with Vault-held credentials, broader native platforms, independent local learning/grading/reuse, and reviewed production promotion (keeping `.100` KB-free) remain open; deterministic process fixtures do not establish live provider acceptance.

## Acceptance gates

- Native fixtures for every supported wire/harness, including interleaved tool IDs, reasoning, attachments, errors, cancellation, user questions, approvals, and unknown native content.
- CLI and browser produce equivalent canonical logs for equivalent interactions; fresh browser replay renders the same state as the live stream; switching devices mid-turn retains intermediate content and pending operator controls.
- Repeated ingress/harness observations do not duplicate messages or tool results; cross-session cursor/control replay and forged actor/provider identities are rejected.
- Vault credentials stay out of canonical events, browser state, model context, and diagnostics.
- No supported model-output path falls back to terminal scraping or a legacy event vocabulary.

## Rejection note (2027-01-01)

- **State:** rejected
- **Reason:** Shipped core baseline remains active on testing; remaining acceptance gates require live external OAuth/subscription credentials, interactive browser permission UX, and reviewed production promotion (.100).
