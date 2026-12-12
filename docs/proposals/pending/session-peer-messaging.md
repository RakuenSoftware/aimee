# Proposal: session peer messaging: one aimee session addresses another

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Owner:** the Go **`aimee` module** (principal ref `30`, `server-go/modules/aimee/`, `src/modules/aimee/module.yaml`, [`docs/modules/aimee.md`](../../modules/aimee.md))
- **Consumes:** Go `postgres` (`docs/modules/postgres.md`) for durable DB1 storage, Go `execution-policy` (`docs/modules/execution-policy.md`) for pre-delivery verdicts, `audit` (`docs/modules/audit.md`) for WORM governance capture, the C presence registry (`src/headers/presence.h`, read-only) for live announcements and turn liveness, thin-client mTLS ([`tiered-llm-p8-thinclient-mtls.md`](../done/tiered-llm-p8-thinclient-mtls.md)), and MCP/ACP protocol surfaces (`src/modules/protocols/`).
- **Does not consume:** `delegates` (delegation is hierarchical parent→child; peering is lateral between independent sessions).

## Thesis

Most inter-agent paths in Aimee are hierarchical (parent→delegate or client→session). Peer messaging lets one running, independently-owned Aimee session address another session **as a peer** with broker-stamped provenance, pull-based inbox delivery, cross-owner grants, channels, and deadlock/hop bounds — all brokered inside the Runtime so every message crosses the event bus and no backend-specific code is needed (a Codex-backed session and a Claude-backed session address each other strictly by session ID or label).

## Current codebase state (what has shipped vs. what remains)

**Major milestone already completed:** the DB1 absorption into `aimee` has shipped! As documented in [`docs/modules/aimee.md`](../../modules/aimee.md), Go `aimee` is now **principal `30`** serving:
- DB1 PostgreSQL domain families on stages `1–19` (event kinds `11777–11795`) via Go `postgres` (`AIMEE_STORE_URL`; SQLite DB1 is retired);
- Peer stages `20–23` (event kinds `11796–11799`): `peer-delivery`, `peer-inbox`, `peer-grant`, and `peer-channel`.

**Shipped and verified in `server-go/modules/aimee/`:**
- Core registry, envelope stamping, pull-based inbox (`Send`, `Reply`, `Ask`, `Take`, `Peek`), directed cross-owner grants, channels (`peer/channel.go`), wait-for cycle detection (`ErrCycle`), hop budget (`MaxHops`), inbox cap (`InboxMax`), non-blocking split-`Ask` wire (`OpSend` with `expect_reply` + `OpCancelWait` + `DefaultWaitExpiry`), and three-level status semantics (`peer/peer.go`, `peer_capability.go`, `session_directory.go`, `peerwire/`).
- MCP core-floor exposure for `peer` (`command=send|inbox|reply`) and session registration (`mcp_session_register`, `chat_session_register`).
- `DB1Directory` (`server-go/modules/aimee/session_directory.go`) implemented and tested against the Go PostgreSQL `sessions` family.

**Concrete remaining gaps in the current codebase:**

1. **Directory default still off (`NoDirectory`):** `server-go/modules/aimee/process/process.go:61` still defaults to `NoDirectory{}` unless `AIMEE_PEER_DIRECTORY=db1` is explicitly set in the environment — a holdover from the now-retired C SQLite DB1 store that collapsed missing vs. failed lookups. Because Go `aimee` now owns PostgreSQL `sessions` directly on principal `30`, `DB1Directory` can be made the default.
2. **D3 — Live presence announcements (`Notify` unwired):** `peer.Options.Notify` (`server-go/modules/aimee/peer/peer.go:250`) has no production Runtime wiring into the receiver's presence-event stream, so attached human observers do not see peer messages arrive in real time.
3. **D6 — Governance tap and `execution-policy` pre-delivery verdict unwired:** Peer sends are not yet gated synchronously through `execution-policy` before delivery, nor recorded as governed action-class events in the WORM audit chain, and receiver context rendering does not yet enforce the distinct non-operator peer role (`A7`, `A9`).
4. **P5 — Inboxes and grants are still in-memory only:** `peer_inbox` and `peer_grants` are not yet persisted in DB1 PostgreSQL via `postgres` (no migrations in `server-go/modules/aimee/families/`, no restart survival, and no post-expiration orphan sweep marking undelivered rows `undeliverable`).
5. **Surface completeness (MCP/ACP & `/v1` edge):**
   - MCP currently exposes `send`, `reply`, and `inbox` only — `ask` (blocking/polling with cycle refusal), `label` / directory listing, `channel` join/leave/send/members, and `grant`/`revoke` have no production caller.
   - ACP mirroring (for external Codex/Claude ACP clients) is not started.
   - `server-go/modules/aimee/peer/http.go` defines an HTTP handler that nothing mounts. Under the **Module Doctrine** ([`docs/ARCHITECTURE.md`](../../ARCHITECTURE.md)), Go modules never bind HTTP sockets; if `/v1/sessions/*/peer*` HTTP routes are exposed to thin clients, C owns the `/v1` HTTP edge and forwards to principal `30` stages `20–23` over the event bus, and the unmounted module-local HTTP server code should be retired or reduced to pure request/response codecs.

## Design invariants (preserved)

- **Runtime-local brokering:** No Runtime↔Runtime federation and no client-to-client sockets.
- **Pull-based delivery:** `Send` appends to the receiver's inbox without taking the turn lock; mid-turn sessions are never preempted; `Ask` waits on the asker's own inbox and degrades to `Send` on timeout (`ErrTimeout` + `askID`).
- **A peer is not an operator (D5):** Broker stamps immutable `from_*` and `origin_session` provenance. Peer messages render in a distinct non-operator role and can never satisfy approvals, confirmations, or borrow the receiver's `execution-policy` principal.
- **Non-blocking bus stages:** No bus handler blocks waiting for a reply (respecting `moduleMaxInFlight`); `Ask` records a TTL-bounded wait-for edge and returns immediately while the caller polls.
- **Fail-closed authorization & no silent truncation:** Over-long bodies return `ErrTooLong`; unknown session inbox reads return a refusal (`no_peer`) rather than an empty inbox.

## Remaining phases

1. **Wire `DB1Directory` as default:** Remove the `AIMEE_PEER_DIRECTORY=db1` opt-in gate in `server-go/modules/aimee/process/process.go` now that Go PostgreSQL `sessions` distinguishes `missing` from `failed` on principal `30`.
2. **D3 + D6 — Presence notification, `execution-policy`, and non-operator context role:** Wire `Notify` into the presence stream for live human visibility; invoke `execution-policy` synchronously before delivery and emit governed action-class audit events into WORM; render drained peer messages in a distinct non-operator role at the prompt/IR boundary.
3. **P5 — Durable PostgreSQL inboxes and grants:** Add versioned migrations in `server-go/modules/aimee/families/` for `peer_inbox` and `peer_grants` via `postgres`, plus post-`server_session_delete_expired` orphan cleanup marking orphaned rows `undeliverable` (never `delivered`).
4. **P4 — Full MCP/ACP surface & C `/v1` edge alignment:** Expose `ask`, labels/directory, channels, and grants over MCP and ACP; either wire C `/v1` routes over bus stages `11796–11799` or retire unmounted `peer/http.go` handlers in accordance with the Module Doctrine.

## Acceptance criteria

- **Shipped unit-test baseline (preserved):** Existing `server-go/modules/aimee/` `-race` suite (`TestDirectoryAndProvenance`, `TestDeliveryDoesNotPreempt`, `TestMessageSurvivesUnregister`, `TestAskAndTimeout`, `TestAskCycleRefused`, `TestAskCycleTransitive`, `TestHopBudgetTerminatesPingPong`, `TestCrossOwnerGrants`, `TestNoSilentTruncation`, `TestConcurrentSendAndDrain`, `TestThreeOutcomeLevelsStayDistinct`, `TestUnknownSessionIsNotAnEmptyInbox`, `TestAdvertisedStagesMatchTheContract`) and `test_peer_client.c` remain green.
- **Default DB1 directory:** A clean container startup without `AIMEE_PEER_DIRECTORY` resolves live registered sessions from PostgreSQL `server_sessions` and distinguishes missing sessions from store errors.
- **D3 live visibility:** Delivering a peer message emits a bounded preview event on the receiver's presence stream visible to attached clients while the inbox retains the full text.
- **D5/D6 governance & non-operator safety (A7, A9):** Every peer send is evaluated by `execution-policy` before delivery and appears in the event-bus WORM audit chain with its verdict; an integration test proves a peer message cannot satisfy a confirmation, grant a capability, or evaluate policy under the sender's principal.
- **P5 durability:** Messages in `peer_inbox` and cross-owner grants in `peer_grants` survive an `aimee` module restart; expiring a session marks its unread inbox rows `undeliverable` rather than `delivered`.
- **P4 cross-vendor & full verb reachability (A10):** A Codex-backed session and a Claude-backed session complete an `ask`/`reply` exchange, cycle refusal, hop-budget termination, and channel fan-out end to end over MCP/ACP with zero vendor-specific code on the peering path.
