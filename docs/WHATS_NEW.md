# What's new

## 1.3.0: embedded Linux runtime, live SSE streaming, typed-fact memory, and Gemini mid-turn steering

Published [1.3.0](https://github.com/RakuenSoftware/aimee/releases/tag/v1.3.0) upgrades 1.2.x
deployments in place on their existing volumes. See the
[1.3.0 release notes](releases/v1.3.0/RELEASE_NOTES.md) and
[Upgrade from 1.2.x](UPGRADING.md#upgrade-from-12x).

- **Embedded Linux deployment profile and CLI installer (#3305, #3307).** `aimee-runtime-web`
  supports `AIMEE_DEPLOYMENT_PROFILE=embedded`, `AIMEE_WEB_BASE_PATH`, `AIMEE_WEB_BIND`,
  `AIMEE_WEB_NO_TLS` (loopback only), and `AIMEE_UPSTREAM_URL`. `install-embedded.sh` installs
  and hooks up the embedded Linux subset (`install`, `hookup`, `status`, `uninstall`,
  `--smoothllm`, `--from-image`, `--from-tarball`, `--from-source`, `--stage-dir`) as
  `aimee-embedded.service`, and `aimee remote set --token-stdin` keeps enrollment tokens out of
  `argv` and environment variables.
- **Incremental live SSE streaming and API parity (#3226, #3272, #3273, #3274, #3275, #3278,
  #3281, #3289).** `/v1/chat/completions`, `/v1/responses`, and `/v1/messages` stream deltas as
  upstream chunks arrive, filter subagent tool calls inline, accept `max_completion_tokens` and
  the `developer` role, serve `GET /v1/models/{id}`, emit chat SSE keepalives, expose per-model
  `reasoning_effort`, reserve Anthropic prompt-too-long output headroom for compaction, and retry
  once without unreadable media blocks on upstream HTTP 400.
- **Gemini headless steering and async OpenCode plugin (#3263, #3268, #3269, #3270, #3308).**
  The generated `aimee-worktrees.js` OpenCode v2 plugin runs async `Bun.spawn`, tags prompts with
  `<aimee-session-id>`, and triggers fast mid-turn yield on `message.updated`. `gemini_headless`
  drains in-flight host-bridge tool calls for up to 5 seconds, caches `conversation_id`, and
  resumes with `agy --resume` (with single fresh-turn fallback). Prompts pass over stdin (#3236)
  and the proxy runner pools host-bridge channels with transient retry.
- **Typed-fact memory, chatlog synthesis, and recall isolation (`aims-db@879e90c`, #3202 through
  #3306).** Updates the vendored `linux-amd64` memory bundle to `aims-db@879e90c` (TB-scale
  storage, compact v2 posting lists, concurrent read locks, typed-fact projection, WAND top-K,
  and unbounded fixpoint drain with 8 MiB system-commit splitting). Adds whole-session chatlog
  synthesis with PostgreSQL persistence (raw turn dumping off by default), project-scoped recall
  isolation on `/v1/memory/recall` and `/v1/native/primitive`, 16 KiB default ingress budget with
  5000 ms non-receipt deadline, graceful memory-offline degradation with a dashboard alert, plain
  restarts on synthesis model swaps without cascade retraction, and word-bounded person-name
  Vault screening.
- **Storage, WORM audit, code-index framing, and `ouroboros-ring` `v0.16.1` (#3238 through #3251,
  #3266, #3267, #3291 through #3300).** Adds online WORM rotation with a sealed archive prefix,
  partial clones and automatic idle workspace/mirror GC, retired Qdrant collection cleanup,
  Compose log rotation (`50m` x `3`), `MALLOC_ARENA_MAX=2`, 16-file / 384 KiB code-index stage
  frames, short project/cwd hint resolution, built-in op dispatch on `POST /v1/commands/<method>`,
  HTTP response truncation fixes, and `ouroboros-ring` `v0.16.1` (retiring 35 thin shim C files).

## 1.2.1 and 1.2.2

- **Large repositories seal within bounded deadlines (1.2.2, aims-db #17).** Code-index seal,
  retire, and project delete now process one staging bucket per step with deadline checks between
  buckets. See the [1.2.2 release notes](releases/v1.2.2/RELEASE_NOTES.md).
- **The dashboard's administrator can save the memory backend (1.2.1, #3140).** Browser
  configuration saves now forward the signed-in account; refusals return 403 with the server's
  message.
- **Agents can read why CI failed (1.2.1, #3140).** `aimee git pr failures number=N` (the
  `git_pr` tool's `action=failures`) names each failed job, the step that failed, and the tail of
  its log. See [Git](modules/git.md#why-ci-failed) and the
  [1.2.1 release notes](releases/v1.2.1/RELEASE_NOTES.md).

## 1.2.0: code is memory

A clean install, not an upgrade: the Server's code index moves into aims-db memory (default
branches only), the thin client keeps a local tree-sitter index of the checkout it works in, and a
Qdrant `aimee-vectors` service joins both stacks. See the
[1.2.0 release notes](releases/v1.2.0/RELEASE_NOTES.md).

## After 1.0.2: memory leaves the application image

This is the largest change since [1.0.2](https://github.com/RakuenSoftware/aimee/releases/tag/v1.0.2).
Read [Upgrading](UPGRADING.md#upgrade-from-102) before starting this release on an existing
deployment.

- **Memory is a new, separate implementation that ships in the image.** The built-in Go memory
  owner, the Cognee adapter and their evaluation tools were removed from the public tree. Memory
  is now served by the aims-db database and its Aimee memory module, vendored as a binary bundle
  and provisioned for each deployment at first start by the one-shot `aimee-memory-init` service.
  After an image update the installation is prepared again and the stored memory is kept. Aimee
  keeps the generic memory SDK, the module transport and the host-side guarantees of a
  provider-bound request. The bundle exists for `linux/amd64`. A KB serves global and every
  project and workspace by default; `AIMEE_MEMORY_SHARED_SCOPES` can restrict it. See [Memory boundary](MEMORY.md) and
  [Deployment](DEPLOYMENT.md#memory).
- **Existing memories are kept and can be carried forward.** The 1.0.x memory tables are retained
  by the upgrade. `scripts/upgrade/migrate-memory.py` exports the active records read-only and
  imports them through the public store command, idempotently, for both
  a Server's personal memory and a KB's shared memory.
- **Every module process is Go.** The C module processes were retired and C that no shipped binary
  reaches was removed. The C resource hosts, the CLI and the bus embedding remain.
- **The event bus is consumed by contract.** The ouroboros ring lives in its own repository and
  is pinned in `dependencies/ouroboros-ring.json`; the in-tree core copy is gone.
- **Idle instances do no polling.** Ring events leave the host as they are stamped.
- **Session cache with compare-and-set receipts.** A per-session cache in the Server store lets
  a host component commit a value against an expected revision and read back the receipt.
- **Owner calls are bounded by the receipt deadline.** Ingress pre-injection passes the remaining
  deadline, at most 500 ms, to each memory-owner call instead of a fixed timeout.
- **Oversized requests are always `request_budget_exceeded`.** When a memory implementation has
  already refused an oversized input, the wire fence still evaluates the deployment and caller
  byte budget and reports a definite overflow as HTTP 413, so every implementation classifies the
  same input the same way. Nothing is sent in either case.
- **One `[DONE]` on streamed chat completions.** `/v1/chat/completions` with `stream: true`
  ended with two `data: [DONE]` events; it now ends with one.
  Import also protects retained legacy SQL payloads and the export snapshot with authenticated
  Vault references, preserving rows, revisions and lifecycle state. See the upgrade guide for
  the host-side `--psql` and container-side API transport commands.

## Browser chat uses the canonical IR session log

The existing web GUI now renders canonical model messages, thinking, tool arguments and results
from an ordered Server-owned log. Live delivery and replay use the same reducer; reconnecting
from another machine replays committed events, and closing a tab does not cancel the running turn.
The web backend forwards canonical bytes without rebuilding model events.
Direct primary sessions now retain canonical history across model changes and reload it from
owner-checked checkpoints in that same log. Provider transcripts are imported only for legacy
sessions. Compaction checkpoints preserve the executed history without replacing the original
observation events. Transcript reads no longer have a separate 1 MiB buffer ceiling.
Untouched native Anthropic requests preserve client cache breakpoints and TTLs; typed edits
force rebuilding instead of replaying stale content.

Qualified Linux Codex and Claude primary/delegate turns now use the Server-owned canonical
execution path. The SDK receives an opaque scheduler trigger and a local capability in a private
launch home. The Server retains Vault credentials, supplies complete original model context and
executes original tool calls through the supervised registry. Original typed responses supply
streaming, durable history and final results. SDK-normalized arguments cannot become effect input.
Native compaction uses the canonical session owner; asynchronous seeded runs preserve full context,
workspace scope and cumulative usage. Codex npm commands resolve their matching held native binary.

Twenty actual-SDK journeys pass locally across API-key and Vault OAuth paths, including credential
rotation, tool execution, compaction, replay, resume and seeded execution. Browser operators reply
through authenticated, session/turn-bound control requests; actual root-UDS operator question,
replay and reconnect journeys pass in the published qualification checkpoint. Session-selected models now survive daemon restarts. Actual Codex/Claude crash and
interrupted-question journeys verify source-bound unknown outcomes, explicit new-action permission,
denial suppression and replay without repeated effects. Delegates own private canonical controls;
expanded browser transcripts send replies to the exact child. Strict web reply validation preserves
original JSON bytes. KB-free configured-test grading and source-bound delegate observations/reuse
are implemented with actual-store coverage. Legacy import records exact/normalized fidelity,
explicit refusal or a passive archive; large messages and retained sources use bounded chunks.
Final exact-head CI, live subscription acceptance and reviewed production promotion remain
pending. No KB service is enabled for production `.100`.

CLI index discovery now registers a missing canonical repository through the existing bounded
client ingest path before querying it. Main checkouts and linked worktrees retain the caller's
project scope; an unavailable registry does not trigger an upload.

## Canonical result ownership and workspace probes

Internal HTTP and host-owned native execution retain complete canonical output, including signed
reasoning, tool identities, usage and opaque adapter sidecars. Selection and repair transfer that
owned output; display annotations preserve the original observation. Optional pure-text result
reuse now stores canonical snapshots under the exact admitted request and authenticated owner.
Credential-backed calls and captured user turns execute through their existing owners.

Native hooks preserve their enclosing workspace lease and use the approved server resource for
memory interception and filesystem policy probes. Verification requires an explicit clean-tree
reply; a missing module or malformed state cannot reuse an earlier successful check. Windows and
macOS thin-client checks now run for executable changes targeting testing as well as main.

Process completion no longer manufactures a KB `fixes` relationship. Independent local task grades
and next-run learning reuse remain unfinished; these changes do not claim a completed migration.

## Browser chat repairs

Browser chat now forwards the authenticated actor to Runtime and displays tool lifecycle events.
Direct primary model sessions emit the same activity as the existing agent path. Credentials remain
in the environment Vault; tool lifecycle events carry tool names rather than credential material.
Hook installation also preserves separate MCP and hook files when existing configurations are large.

## Release history

| Application release | Published | Summary |
| --- | --- | --- |
| [1.3.0](https://github.com/RakuenSoftware/aimee/releases/tag/v1.3.0) | 2026-12-21 | Embedded Linux profile and installer, live SSE streaming and API parity, typed-fact memory (`aims-db@879e90c`), chatlog synthesis, recall isolation, online WORM rotation, `ouroboros-ring` `v0.16.1`, and Gemini mid-turn steering. In-place upgrade from 1.2.x. |
| [1.2.2](https://github.com/RakuenSoftware/aimee/releases/tag/v1.2.2) | 2026-12-06 | Bucketed code-index seal, retire, and delete in `aims-db` so large repositories publish within 15-second request budgets. |
| [1.2.1](https://github.com/RakuenSoftware/aimee/releases/tag/v1.2.1) | 2026-12-06 | Dashboard administrator account forwarding on config saves, `aimee git pr failures`, bounded code-index requests, and paginated PR attribution. |
| [1.2.0](https://github.com/RakuenSoftware/aimee/releases/tag/v1.2.0) | 2026-12-06 | Code is memory (default branches in `aims-db` + Qdrant `aimee-vectors`), local thin-client tree-sitter checkout index. Clean install from 1.1.x. |
| [1.1.0](https://github.com/RakuenSoftware/aimee/releases/tag/v1.1.0) through [1.1.9](https://github.com/RakuenSoftware/aimee/releases/tag/v1.1.9) | 2026-11-10 to 2026-12-05 | Vendored `aims-memory` bundle provisioned by `aimee-memory-init`, Go-only module processes, external `ouroboros-ring` contract, and Vault PII custody. |
| [1.0.1](https://github.com/RakuenSoftware/aimee/releases/tag/v1.0.1) and [1.0.2](https://github.com/RakuenSoftware/aimee/releases/tag/v1.0.2) | 2026-10-16 | Five signed native-memory 0.3.3 model bundles (`Gemma4 E2B/E4B/12B/26B A4B`, `Qwen3.8 27B`) and follow-up fixes. |
| [1.0.0](https://github.com/RakuenSoftware/aimee/releases/tag/v1.0.0) | 2026-10-11 | Go PostgreSQL provider for both roles, native-memory source delivery, hardened correction review and refusal identity. |
| [0.4.6](https://github.com/RakuenSoftware/aimee/releases/tag/v0.4.6) | 2026-09-27 | Memory reliability, authenticated async ownership and validated upgrade paths. |
| [0.4.5](https://github.com/RakuenSoftware/aimee/releases/tag/v0.4.5) | 2026-09-22 | Shared Go memory owner and bus client; provider probes and webchat repairs. |
| [0.4.4](https://github.com/RakuenSoftware/aimee/releases/tag/v0.4.4) | 2026-09-09 | Setup, private indexing and worktree repairs. |
| [0.4.2](https://github.com/RakuenSoftware/aimee/releases/tag/v0.4.2) | 2026-09-07 | One application image, immutable role, separate PostgreSQL service, ordinary storage default. |
| [0.4.0](https://github.com/RakuenSoftware/aimee/releases/tag/v0.4.0) | 2026-09-01 | Runtime and deployment transition; historical notes below compare against 0.2.192. |
| [0.3.0](https://github.com/RakuenSoftware/aimee/releases/tag/v0.3.0) | 2026-08-04 | Intended public release, including reviewed startup, identity and ingest fixes. |

## What 1.0.0 adds

The integration tree retires the DB2/native libpq provider in favor of the Go PostgreSQL module
for both roles, adds enrolled model-neutral native-memory source delivery, and hardens correction
review, rejection identity and database privileges. Current database startup retains fresh
provisioning and credential refresh; automatic legacy database/role reconciliation is removed.
See [Upgrading](UPGRADING.md) before reusing an older store.

[PR #3005](https://github.com/RakuenSoftware/aimee/pull/3005) adds the generic memory contract and
Cognee adapter, with required real-provider CI and deployed native/Cognee validation. Its implementation
is not part of the published 0.4.6 image. See the [memory contract](modules/memory.md#memory-backend-contract).
The native-memory 0.3.3 plugins are packaged as five signed model bundles for application 1.0.1.
Their [installation guide](releases/v1.0.1/README.md) identifies the server export prerequisite
and verification commands. The signed 0.2.3 stage remains historical evidence.

## 0.4.6: memory reliability

- Retrieved memory carries its owner and source revisions through context assembly and final
  provider dispatch. Changed, hidden, expired, or erased sources cannot reuse an old binding.
- Corrections, retries, derived relationships, and embedding generations retain their governed
  identities across restarts. Erasure prevents old derived content from returning.
- Memory hygiene raises reviewable proposals. Model-authored corrections require an authenticated
  review decision before they replace authoritative content.
- Native asynchronous runs persist their authenticated session ownership before tool execution.
  Assertion indexing yields to concurrent source edits without losing pending work.
- The release preparation includes frozen invariant checks, provider-boundary regressions, and deployment,
  encrypted-storage, upgrade, and rollback gates. These checks do not establish a model-quality
  improvement. Adaptive policy promotion remains deferred, and clean retry remains opt-in.

See the [0.4.6 preparation record](validation/release-0.4.6-preparation-2026-09-27.md)
for the point-in-time artifact and upgrade validation; publication is recorded in the release above.

- Webchat opens conversations from the top session tabs; Chat no longer appears in the left panel.
  Final answer polling updates the existing reply instead of adding a duplicate. Refreshes preserve
  newer messages and pending session changes, and project pickers change the session binding only
  when you select or clone a project.

## 0.4.4 repairs setup, private indexing, and worktree enforcement

0.4.4 is a patch for existing 0.4.x installations. Keep the instance volumes, account,
client identities, and memories when upgrading. Release validation is recorded in
[the 0.4.4 report](validation/release-0.4.4-2026-09-09.md).

- Ordinary non-Git folders no longer require a worktree. The existing
  `require_session_worktree=false` setting disables automatic worktree creation,
  hook path routing, and worktree write restrictions. Remote hooks use the authenticated
  client’s filesystem scope and recover their identity after a server restart.
- A fresh account opens the setup wizard even when the browser remembers dismissing setup
  on a previous installation.
- Organization cloning reports each repository as it completes. If a response is lost,
  the wizard and Projects page check the published inventory before continuing. An
  unconfirmed clone pauses the queue; a confirmed clone is not submitted twice.
- Private code scans and graph queries have separate bounded deadlines. Graph expansion
  joins references and definitions around the requested files, allowing large repositories
  to answer search and blast-radius requests without the previous whole-repository join.
- Source spans recover bounded, hashed content from the published private index, including
  detached client uploads. They are snapshots: publish a new scan to refresh them.
  A file's edit blast radius no longer makes an otherwise readable source file sensitive.
- Hidden configuration files are excluded from collection, and the private index accepts
  the collector's explicit `.gitmodules` build manifest. These files previously caused
  entire repository scans to fail. Hidden directories and credential files remain excluded.
- Registering a detached workspace no longer claims that a runner is connected. Requests
  fail promptly when no client is serving it, instead of occupying shared request slots.
- Audit SHA-256 remains deterministic after OpenSSL cleanup. Existing damaged audit segments
  still fail verification; this patch does not silently rewrite or discard audit evidence.

## 0.4.0 changed the deployment and runtime

0.4.0 is a one-way upgrade. It removes the combined image, the work queue, the generic inference gateway,
the interactive TUI, and the generic RPC transport, and it will not read a 0.2 deployment back.
Read [Upgrading](UPGRADING.md) before you start, not after.

The detailed transition notes below use **v0.2.192** as a historical comparison baseline.
They span work delivered through 0.3.0 and later 0.4 releases; they are not a claim that 0.2.192
remained the latest release until 0.4.0. **0.3.0 was intended and published on 2026-08-04.**

The 0.2.196 publication on 2026-07-27 remains marked prerelease. Its mid-cycle status is separate
from the intended 0.3.0 release. Use current setup and upgrade guides for deployment commands;
the transition notes retain earlier embedded-KB topology for historical context.

## The event bus is the change everything else rests on

Every daemon now has a bounded shared-memory event bus. It is the largest architectural change in
this cycle.

- One C host routes typed events between private client queue pairs.
- C and pure-Go clients share frozen wire vectors; Go needs no cgo.
- Small payloads stay inline. Large payloads use generation-checked arena leases.
- Requests, replies, cancellation, fan-out, backpressure, overflow, and client reap have explicit
  contracts.
- The host stamps one sequence before routing and exposes one full-stream tap.
- Capture materializes payloads into CRC-checked records for exact observational replay.
- The measured dispatch path is about 134 ns per event against a 1,000 ns gate on the reference
  host.

The audit path is the first load-bearing consumer. Governed actions, memory mutations, semantic
guardrail events, vault access, sandbox isolation degradation, MCP activity, and tool outcomes now
use the bus instead of direct side logs. Accepted events drain to the WORM ledger or their typed
store. Graceful shutdown drains the rings and flushes capture; queue failure is counted and logged.

The same contract opens the next set of changes: separately shipped modules, external attachment,
workflow events, uniform policy checks, and full-stream telemetry. Those consumers land separately;
the bus does not pretend they are all complete today.

See [Event bus](EVENT_BUS.md).

## The C core is splitting into modules, and the control plane moved to Go

- The C core is being split into owned source modules with narrow public headers, dependency
  checks, descriptors, and generated module documentation.
- The workflow control plane moved to Go. The C server remains the runtime and storage owner while
  Go owns workflow scheduling and browser control-plane work.
- The old plugin loader is gone. Optional modules attach through explicit contracts instead of
  loading arbitrary code into the core.
- The MCP adapter can be installed into either server or KB and reports tool activity through the
  event bus.
- Configuration fields, `/v1` operations, and provider messages are moving to table-driven,
  versioned contracts instead of duplicate switch statements.

## Audit is hash-chained, and remote writes are refused until identity is configured

- The action audit store is hash-chained and checkpointed. Verification, sealing, snapshots,
  provenance, retrieval traces, and fidelity checks use the same WORM surface.
- Capture coverage moved from scattered call-site logging to the event-bus tap for migrated paths.
- Vault reads, sandbox posture, MCP calls, tool completion, and memory writes now carry a principal,
  verdict, and bounded evidence into the audit path.
- The credential vault is the single server-side store for agent keys and OAuth tokens. Plaintext
  agent-key files and per-session credential pushes are retired.
- mTLS enrollment issues an identity per thin client. Revocation is checked per request.
- Remote user writes now require a KB-signed identity, server/team/JWKS trust, and an exact subject
  grant. The old global `remote_writes` setting authorizes nothing.
- Organization catalogs add model allowlists, budgets, rates, spend reports, AWS Bedrock, and
  egress authority.
- TPM 2, PKCS#11, KMS, reseal recovery, and external WORM witnesses are available for hardened
  deployments.

## Workflows are typed and validated before a run starts

- The Go workflow engine schedules parallel slices, retries, review loops, live forge work, and
  merge recovery.
- Typed workflow blocks replace implicit pipeline steps. Validation checks edge targets, input ports,
  artifact types, required parameters, and roundtable structure before a run starts.
- Watched-proposal triggers can create runs. Trigger mode is recorded, but current Go scheduling does
  not change between `autonomous` and `interactive`.
- A human gate always parks. Autonomous mode cannot approve one.
- Roundtable findings feed the next author pass instead of disappearing at a boolean verdict.
- A complete pre-supplied proposal can advance without being rewritten; a failed attempt with no
  proposal still fails.
- Agent admission limits apply globally and per workflow. Saturated agents are routed around.
- A merge conflict, missing commit, lost replay, or exhausted gate returns a named terminal or
  parked state instead of silently advancing.

## Delegates run sandboxed, and a roundtable's findings feed the next pass

- New installs create their first agent in the wizard and ship one canonical default roundtable.
- Delegates route by role and persona, then retry another viable agent unless a seat is pinned.
- Roundtable seats run in parallel, can pin a model or choose randomly, and require repository
  evidence. A reasoning chair removes unsupported findings before the final result.
- Model context and output limits come from the registry. Retry preserves the tool contract.
- Write-capable delegates get isolated worktrees. Container delegates default to no network, no
  credentials, bounded processes, and an explicit toolchain.
- Every new session gets its own branch and worktree at session start, cut from the repository's
  default branch. This now covers MCP sessions, which previously ran against the shared checkout.
- Session worktree keys are derived from the whole session id. They were the first 16 characters,
  which collided for ids built on a shared prefix and let concurrent sessions overwrite each other in
  one checkout. Existing worktrees move to the new key on next session start; a clean one is
  reclaimed automatically, and one holding uncommitted or unpushed work is kept and reported.
- Package installation goes through a mediated cache and policy gate. Custom delegate images,
  package sets, and Dockerfiles are supported without giving the agent the Docker socket.
- Local CLI agents execute on the thin client when the workspace is remote. Their login and working
  tree stay there.
- Claude CLI delegation is opt-in because unattended use may not fit a personal subscription's
  terms.
- The host AI's own sub-agent launchers can be blocked so delegated work keeps the same policy,
  budget, worktree, and audit path.
- Roundtable cost caps are optional. When set, they include every seat and chair call.

## Routing is table-driven, and context is budgeted rather than truncated

- All provider traffic passes through one canonical request and response IR.
- OpenAI Chat Completions, OpenAI Responses, Anthropic Messages, Gemini, Mistral, Bedrock, and local
  OpenAI-compatible servers share the same policy and accounting stages.
- Response parsing accepts provider-specific wire shapes only at the edge. The core sees canonical
  text, reasoning, tool calls, usage, and errors.
- The economizer adds deterministic folding, provider-aware cache alignment, and command-aware tool
  output condensation. Full output is spilled for recovery.
- Model metadata, provider catalogs, quota, cost, cache, and fallback decisions are visible through
  the CLI and dashboard.

## Retrieval answers with evidence, and abstains when it has none

- The KB container can own a private PostgreSQL 18 cluster with pgvector and pgvectorscale. An
  export helper moves that data to an external PostgreSQL server.
- The KB owns embedding, retrieval, curation, and code-index storage. Embedding runs in the KB or at
  its configured endpoint; local synthesis uses a model-specific `aimee-llm-e2b` or
  `aimee-llm-e4b` sidecar, and remote synthesis uses its configured endpoint.
- Cross-repository symbol and dependency edges now feed caller lookup, search, and blast radius.
- CSS migration analysis adds a style graph, dead/conflicting-rule checks, and an optional isolated
  Chromium sidecar for computed-style verification.
- Thin clients push workspace and document bytes. The server does not read a remote client's path.
- Structured PDF ingestion can preserve coordinates, tables, visual crops, OCR, assets, and page
  citations behind separate feature gates.
- Retrieval gained typed facts, contradiction tracking, abstention, evidence audits, progressive
  disclosure, and configurable fusion.

## Recall reads the assertion store, and a failure that repeats becomes a reviewed procedure

The pieces for this existed before: bitemporal assertions, authority-ranked corrections, auditable
evidence mentions, candidate quarantine, reviewed promotion. What was missing was a loop joining
them that could be measured end to end. That loop now exists, and it is default-on for prompt
assembly.

- Recall searches the canonical assertion store directly. World time and belief time are independent
  axes, so "what was true then" and "what we believed then" are separate questions.
- Current assertions are what recall returns by default. Historical recall is opt-in, so a retired
  value never arrives mixed in with a live one.
- A model-extracted claim carries the exact byte span and a hash of the region it came from. A claim
  that cannot name its evidence does not commit.
- Lexical and vector legs fuse late, under a similarity floor, with bounded graph expansion that is
  temporally filtered and scope-checked at every hop. Each result carries its retrieval trace.
- Repeated failures and successful recoveries become evidence-linked observations once two
  independent sessions show the same thing. One session is a coincidence and does not qualify.
- An observation can raise a procedural proposal, which goes through the review gate already used
  for learning, carrying applicability, expiry, evidence, and rollback metadata. Nothing promotes
  itself.
- Context assembly is typed. Current assertions, historical assertions, episodes, summaries,
  observations, reviewed procedures, and recent working context each get a channel with its own
  budget, packing trace, watermark, and trust boundary.
- Retrieval sufficiency is scored separately from answer correctness, so a wrong answer over
  sufficient evidence and a wrong answer over missing evidence stop looking alike in the results.

The master assembler and each channel keep a request-level opt-out. See
[Knowledge](KNOWLEDGE.md) for the contract and the
[validation report](validation/temporal-assertion-learning-loop.md) for the deployment evidence.

## One managed stack replaces the combined image

- The all-in-one `aimee-combined` image is retired. Use the managed server or the split server and
  KB stack.
- New KB containers run PostgreSQL privately when `AIMEE_DB2_URL` is not set. Existing external
  databases remain supported.
- The server generates a dashboard login on first boot when the deployment supplies none, and prints
  it once to the container log. That login is a real local PAM account, not a separate credential
  store, so replacing it later is an ordinary account change.
- To choose the login yourself, seal `AIMEE_WEBCHAT_USER` and `AIMEE_WEBCHAT_PASSWORD` with
  `scripts/aimee-compose-vault-bootstrap.sh` before the first `up`. Exporting the two variables and
  running `docker compose up` does not work on the managed compose file: it keeps them out of the
  server's `environment:` block on purpose, because anything listed there stays in `Config.Env` for
  the life of the deployment. Supply both or neither.
- Linux, macOS, and Windows use the same DB-free thin client and native TLS backend.
- Server-to-KB mTLS pooling and resident thin-client HTTPS keep-alive now default on. The measured
  compression flags remain off because they saved bytes but missed the latency gate.
- A configured remote is exclusive. The client no longer falls back to a local Unix socket for a
  subset of hooks, optimization, or delegate probes.
- `aimee remote set` stores the supplied bearer, pins the server certificate, and enrolls Linux
  mTLS clients. It does not rotate the bearer. Verify the fingerprint out of band.
- The browser adds projects, git credentials, OAuth, SSH cloning, workflows, logs, settings, a live
  graph, and per-user VS Code.
- The dashboard is panel-based and user-configurable; operational logs moved to their own page.
  Settings now edits the allowlisted typed config instead of a copied subset.
- Remote index and workspace operations upload content from the thin client. Claude CLI execution
  can stay on that client with its existing login and worktree.
- The attention guard is inert unless enabled. Remote writes are fail-closed until identity trust
  and per-user grants are configured.

## What is gone, and what to use instead

- Interactive `aimee chat` and the bare-command TUI. Use the browser, MCP, ACP, or a compatible API
  front end.
- The `aimee work` queue and its routes, tools, and database tables. Export old rows before upgrade
  if you need them.
- `aimee migrate v2`, whose server operation had already been removed.
- The combined appliance image and its compose file.
- The generic `aimee-llm` gateway and the separate reranker. Embedding is a KB role. Local synthesis
  uses a model-specific `aimee-llm-e2b` or `aimee-llm-e4b` sidecar instead of a generic gateway.
- The legacy KB Unix-socket autostart path.
- Client-held plaintext agent credentials and the session credential-push endpoint.
- The generic `/v1/rpc` transport. Named `/v1` routes are authoritative.

## If you installed from a mid-cycle tag

This section records fixes made during the earlier deployment transition. The `v0.2.196`
prerelease predates the intended 0.3.0 release; it must not be treated as equivalent to it.
Use the release comparisons to establish which fixes an installed build contains. The embedded
models and database commands below describe their historical deployment, not the current Compose stack.

- **The generic `aimee-llm` gateway is retired.** Embedding is owned by the selected KB and can run
  inside it or at its configured endpoint. Local synthesis uses a model-specific sidecar; remote
  synthesis uses the KB's configured endpoint. After the wizard selects the
  bundled embedder, a fresh install embeds with no download and no second service. Set the embedder
  before you ingest. A later change is a data migration: the guarded reset handles a dimension
  change, while a same-dimension vector-space change needs a fresh KB_STORE and source re-ingestion.
- **A clean install could enrol no identity and store zero vectors.** The published config snapshot
  did not match what `legacy_config_read` returned on the cached path, so first-user enrolment failed
  silently and env-var deployments indexed nothing. Both are fixed, and the write and guarded
  dimension-reset routes are now reachable through the managed server.
- **An operator-supplied dashboard login was ignored.** The entrypoint sealed
  `AIMEE_WEBCHAT_USER`/`AIMEE_WEBCHAT_PASSWORD` into Vault and scrubbed them from the environment
  before the PAM account was provisioned, so every install generated a random account instead. The
  supplied pair is now recovered from Vault and provisioned as the account you asked for.
- **Tool-using delegates could not read their own worktree on a compose deploy.** `aimee-server`
  drives a sibling Docker daemon, so a workspace bind source expressed in the server's own container
  path does not exist on the daemon's host and Docker mounts an empty directory in its place. The
  entrypoint now derives the translation from its own mounts.
- **A model that accepts exactly one temperature was sent another.** Provider profiles could only
  supply a default, which any caller overrode, so an agent with no wire provider named had no way to
  pin the value its endpoint requires and every delegated call returned HTTP 400.
- **A delegated shell was gated on config read from disk rather than the live snapshot.** The
  sandbox accessor loaded a whole config on each call, so a containment decision could be made on
  state the published snapshot had not adopted.

Fixes for the KB connection pool, KB error surfacing, ingest durability, shared-cluster entrypoint
reuse, agent removal, session branch enforcement and workflow branch aliasing also landed in this
window.

## Do these seven things, in this order

1. Back up DB1, the KB database, `aimee.yaml`, `agents.json`, vault material, and TLS state.
2. Dump the old sibling PostgreSQL volume before moving to the embedded KB database. The compose
   change does not import it.
3. Export any old work-queue rows before starting the new server; the migration removes the tables.
4. Replace combined-image deployments with the managed or split stack.
5. Re-enroll thin clients and verify the presented certificate fingerprint.
6. Configure server/team/JWKS trust, then grant remote write tiers per exact subject.
7. Run `aimee audit verify`, `aimee status`, `aimee kb status`, and one read/write smoke test after
   the upgrade.

See the [Quickstart](QUICKSTART.md), [Security model](SECURITY.md), and
[generated configuration reference](gen/configuration.md) for the current contracts.
