# Architecture

aimee is a local-first runtime between AI tools, model providers, code, and durable knowledge. It
keeps the thin client separate from stateful services and sends module events through each
instance's bounded bus. Server assists one human; an optional KB serves a shared corpus. Durable
memory in either role is served by a separate implementation behind the generic memory contract.
Its source is private; the image carries it as a vendored binary bundle and each deployment
provisions its own installation ([Memory boundary](MEMORY.md)).
[Server and KB](SERVER_AND_KB.md) is the canonical ownership guide.

## Processes

![Current Server and KB compositions: C resource hosts and bus, supervised Go modules, separate PostgreSQL and evidence stores](images/architecture/processes.svg)

The diagram is a process/ownership view. SQL between modules crosses the local event bus; the
PostgreSQL provider alone owns the database connection. Optional modules depend on placement and
activation. A Go process identity is not a claim that every adjacent C resource handler has migrated.

Both containers use the same application image. A Go `server` or `kb` composition module
establishes the immutable first-boot identity and supervises the standard module processes.
Core's event bus rejects duplicate or conflicting roles. Both compositions deploy the same
PostgreSQL provider with independent databases, local Vaults, and model identities. Every module
process is Go. Each role runs the memory implementation provisioned for it, through a module manifest
and executable grants generated at provisioning; without one the public unavailable adapter runs. The existing
C resource hosts remain during the transition of their domain handlers into Go modules.

| Process | Owns | Does not own |
| --- | --- | --- |
| `aimee` | CLI parsing, local hooks, MCP/ACP stdio, client filesystem access | databases, server policy, provider credentials |
| Server composition | private code, sessions, agents, tools, policy, Vault, provider calls, `/v1` resource plane, the host side of the personal memory contract | memory records and retrieval policy (the installed memory implementation); shared KB corpus; `aimee-wfe` owns workflow lifecycle |
| `aimee-wfe` | workflow definitions, scheduling, artifacts, retries, gates, worktrees, forge lifecycle | agent credentials, KB data, general chat |
| KB composition | shared documents, code graph, retrieval, curation, its model services, the host side of the shared memory contract | memory records and retrieval policy (the installed memory implementation); Server personal memory, workflow state, another KB's corpus |
| `aimee-runtime-web` | browser auth, session proxying, UI delivery; `AIMEE_DEPLOYMENT_PROFILE=embedded` serves behind a host reverse proxy under `AIMEE_WEB_BASE_PATH` | product databases and workflow decisions |
| `aimee-vectors` (Qdrant) | projected dense vectors for aims-db memory records and default-branch code on the private store network | source-of-truth records, authentication, policy |

`aimee-server` and `aimee-wfe` run as supervised peers in the server image. If either exits, the
container terminates both and fails. The C server returns `410 Gone` for retired workflow lifecycle
routes; there is one workflow writer.

The browser, KB console, and optional ambient gateway are clients. They do not bypass the service
that owns the data they display.

The diagram shows an optional KB connection. A standalone Server uses its own embedding and
optional synthesis services with no KB. Routing among several KBs remains a target topology.
See [KB fleet and model placement](KB_FLEET.md).

## Two transports

aimee has two distinct communication layers.

### Between processes and machines

Named `/v1` HTTP routes carry client, browser, server-to-KB, and provider traffic. Local clients use
a filesystem-protected Unix socket. Remote clients use TLS plus bearer or mTLS identity and route
capabilities. The generic `/v1/rpc` endpoint is retired.

The server-to-KB boundary is typed HTTP. `aimee-server` never links libpq or sends SQL. The KB never
opens DB1.

### Inside a daemon

The event bus carries typed module events. It is not a network transport and does not replace
authenticated `/v1` calls.

## Module doctrine

This is the target the migration is moving toward. Where it disagrees with the process table
above, the doctrine is the design and the table is the current state.

C owns exactly four things:

1. the event bus, for inter- and intra-module communication;
2. mTLS, MCP, and communication with the outside world;
3. the HTTP and related APIs that expose internal information;
4. the tap for auditing and governance.

C ends up a small codebase. Everything else, meaning all logic and all state, including registries,
queues, rendezvous, provider and turn binding, and policy, lives in a Go module under
`server-go/modules/`. A concurrency primitive is not transport: a condition variable or a
FIFO is logic, and belongs in Go as channels.

Modules get no HTTP APIs. A module never binds a socket and never accepts a connection.
`runtime-web` and `control-web` are modules and get no exemption: their HTTP surface belongs
to C, while their logic stays in the module and speaks only the bus.

Direct module-to-module communication is forbidden. Every exchange between modules goes over
the event bus, so that governance and auditing see all of it.

External communication is banned from every module, with two structural doors: communication
initiated from outside arrives over the event bus through C, and communication a module
initiates leaves through the `egress` module. Direction selects the door; it never grants a
module the right to open a connection itself. The required `egress` module now owns governed outbound HTTP/SSE for Go process modules,
including providers, embeddings, forge, roundtable and MCP. PostgreSQL and
sandbox transports retain their declared resource-owner boundaries. Transitional C resource paths
remain explicit owners; their existence is not permission for a Go module to dial directly.
See [egress](modules/egress.md).

```mermaid
flowchart LR
    P[producer or module bridge] --> O[private outbound ring]
    O --> H[bus host]
    H --> I[private inbound ring]
    I --> C[consumer]
    H --> T[ordered full-stream tap]
    H <--> R[shared payload arena]
    T --> CAP[diagnostic capture]
    T --> OBS[authorized observability drain]
    P -. declared ledger metadata event .-> O
    H --> DS[durability sink consumer]
    DS --> WORM[(daemon WORM ledger)]
    H -. overflow / producer-reap facts .-> WORM
    CAP -. gap / prune facts .-> WORM
```

Each daemon creates one host. Admitted clients receive a read-only control region, their own queue
pair, and the shared arena. The host owns admission, sequence numbers, subscriptions, routing,
correlations, credits, and client reap.

The current load-bearing consumer is observability:

- governed actions;
- semantic guardrail events;
- server and KB memory mutations;
- vault credential access;
- sandbox isolation degradation;
- MCP and tool-call activity;
- tool completion outcomes.

The host tap writes its own ordered diagnostic stream. Ledger-classified module
calls emit bounded intent/reply metadata through the durable emitter, while
capture gaps, pruning, overflow, and producer reap use direct rare-event sinks.
Those WORM paths do not depend on capture being healthy. Capture can therefore
remain prunable without making an absent interval look idle.

Small events are inline. Large events use generation-checked arena leases. Backpressure is bounded;
a producer blocks or receives `would_block`, and shed delivery is represented by an overflow event.
There is no unbounded host queue.

See [Event bus](EVENT_BUS.md).

## Storage

Server and KB retain independent PostgreSQL stores. Within Server, the `aimee` domain module owns
runtime state, including the canonical session log and the source producers, access, erasure and
replay records that a memory implementation reads. Within KB, the knowledge domains own the shared
corpus. Memory records, revisions and vectors belong to the installed memory implementation and its
own datastore; the public application neither creates nor migrates them.

The Go `postgres` module owns connections, transactions, and migration transport for both roles.
Go modules call it over the local bus; native KB algorithms use session capabilities. Neither
native resource host links libpq. Thin clients and browser clients open no database. Cross-instance
knowledge operations use authenticated `/v1`, not SQL.

The DB2 process and native storage provider are retired. `DB1` survives in Server interfaces and
migration history; older reports use DB2 for the knowledge store. These names do not classify
personal memory as temporary or require shared physical storage. The common
[database contract](DB.md) does not merge deployment identities or existing stores.

Server and the separately credentialed KB WORM worker keep independent SQLite evidence chains.
KB PostgreSQL holds transactional outbox intents and delivery receipts; the worker constructs the
chain asynchronously. Bus observations, committed mutation intent, and chain delivery are separate
milestones. See [Storage ownership](STORAGE_TIERS.md) and [WORM worker](WORM_WORKER.md).

Standard compositions each deploy a separate PostgreSQL container with ordinary storage by default
and opt-in LUKS2, plus an `aimee-vectors` Qdrant service on the private store network for aims-db
dense vector projection (default-branch code included). Active working trees are indexed locally
by the thin client under `~/.cache/aimee/code-index/`. Local embedding is a separate service;
synthesis is optional. Personal memory stays with the Server's own memory implementation even when
a shared KB is connected. For hosts that already run a reverse proxy and need only the browser
chat and local runtime subset, `install-embedded.sh` installs the Linux embedded profile
(`aimee-embedded.service`).

## Memory boundary

The public source keeps the generic memory SDK, the host/module transport and the host-side
obligations of a provider-bound request: context pre-injection, source release and revalidation,
the send guard and provider receipts. It contains no memory datastore. The implementation is built
from a private repository and vendored as a binary bundle under `vendor/aims-memory`: bridge
objects linked into `aimee-server` and `aimee-kb`, a database process, a memory module process and
provisioning scripts.

At first start the one-shot `aimee-memory-init` service provisions the installation for the
instance's role: it generates a memory identity, exact executable grants and an owner key, and
prepares `/opt/aims-memory/<role>`, which the application mounts read-only. Only the
configuration, state and runtime directories are writable, and they live under `private-memory/`
in the home volume. After an image update the installation is prepared again under the same
identity and the stored memory is kept. The implementation declares the public `memory.*`
commands it serves (for example store, search and `memory.verify_receipt`); a command it does not
declare returns `404` from `/v1/commands/`.

Without a provisioned installation the public unavailable adapter runs: it exits before bus
attachment and declares no commands, and the instance reports `missing_module: memory` and is not
ready. Public CI tests the adapter, the SDK, the canonical DB1 producers, the PostgreSQL provider,
the bundle check and the provisioning decisions; it does not build the implementation. See
[Memory boundary](MEMORY.md) and the [memory module](modules/memory.md).

## Request paths

### Local tool hook

1. The coding tool starts the thin client with a small JSON event.
2. The client sends it over the local Unix socket.
3. The server authenticates the socket by filesystem ownership.
4. Policy and guardrails return allow, deny, or context.
5. The action and verdict enter the event-bus audit path.

The client opens no database and starts no daemon. Warm state stays in `aimee-server`.

### Remote thin client

1. `remote.conf` resolves the server URL, certificate pin, bearer, and client identity.
2. Native TLS verifies the endpoint.
3. The server maps the principal to route capabilities and a write tier.
4. Read operations dispatch normally. A write needs an admitted write identity: the first owner's verified certificate-bound grant,
   or a KB-signed identity token with matching server/team trust and the user's exact grant.
5. Workspace and document commands upload bytes from the client; the server never resolves a path
   on the client's machine.

### Personal memory write and recall

1. A client calls Server's ordinary memory API with omitted `store` or `store=user`.
2. The host authenticates the caller and dispatches the command over the local bus to the memory
   implementation selected in the Server's module manifest.
3. That implementation applies user scope, authority and lifecycle policy in its own datastore.
4. It returns the complete record or a budgeted recall envelope. A missing record, an undeclared
   command or an implementation outage never causes a shared-store fallback.

### Shared memory write and recall

1. A client explicitly selects `store=kb` and supplies the intended project/workspace context.
2. Server authorizes the request and calls the configured KB's typed endpoint.
3. The KB host establishes verified caller context and dispatches to the memory implementation
   selected in the KB's module manifest, which applies shared scope, authority, lifecycle and
   retrieval policy.
4. A KB-owned knowledge mutation and its required audit outbox intent commit together. The WORM
   worker delivers the intent to the chain separately.
5. Recall returns scoped evidence. Explicit shared-only recall skips personal composition; Server
   owns any separate context path that combines shared evidence with private identity/preferences.

Correction listing/review retains a KB default and needs explicit `store=user` for personal
proposals. Store selection is operation-specific; neither a numeric ID nor a failed lookup changes it.

### Provider-bound request with memory

1. A frontend (`/v1/chat/completions`, `/v1/messages`, `/v1/responses` or the browser) is decoded
   into canonical IR.
2. Ingress pre-injection asks the memory implementation for project-scoped context (default **16
   KiB** budget) and a source release, bounded by the request's receipt deadline (default **5000
   ms** for non-receipt calls). A refusal marks the request context refused and releases unused
   source tickets; when the memory module is offline, requests degrade cleanly and surface a
   dashboard alert.
3. The wire fence applies the deployment and caller byte budget to the exact provider bytes,
   revalidates the released sources, and acquires the send guard. A request that overflows the
   budget is refused as `request_budget_exceeded` (HTTP 413) even when the memory implementation
   had already refused it, so the same input is classified the same way with any implementation.
4. One provider translation happens at the edge, streaming SSE deltas incrementally across OpenAI
   Chat, OpenAI Responses, and Anthropic upstreams with inline subagent tool-call filtering.
   Prepared and observed provider receipts are appended to the host's WORM ledger; the response is
   persisted to the canonical session log.

### Delegate turn

1. The server admits a role/persona request against agent limits, budget, policy, and credentials.
2. The workspace authority selects a local, remote-runner, or isolated-container backend.
3. Provider requests become canonical IR, then one provider translation at the edge.
4. Tool calls pass schema, policy, worktree, and sandbox checks.
5. Tool activity and outcomes publish to the event bus.
6. The server returns a compact result and preserves the durable job, cost, and audit record.

### Workflow run

1. **Admit immutable input.** `aimee-wfe` validates and snapshots the definition and request.
2. **Persist before dispatch.** The scheduler writes the transition before starting work.
3. **Cross a typed resource boundary.** Agent and roundtable work calls the C server; credentials never enter
   the workflow rows in DB1.
4. **Confine each slice.** Every child gets its own worktree and branch.
5. **Keep evidence separate.** Verification, review, merge, and forge operations produce distinct artifacts.
6. **Stop at human authority.** A human gate parks until a browser or API decision arrives. The service stores
   a hashed approval artifact and lifecycle event, not a cryptographic principal signature. A crash
   resumes from the durable event log.

## Trust boundaries

The important boundaries are:

- **local user to local socket:** filesystem permissions are the identity;
- **remote client to server:** TLS, certificate pinning, bearer/mTLS identity, route capabilities,
  and write grants;
- **browser to server:** browser login, CSRF protection, principal propagation, and the same server
  authorization;
- **server to KB:** service bearer/TLS plus typed APIs;
- **workflow to resource plane:** local attested peer plus narrow internal operations;
- **agent to workspace:** assigned worktree and path policy;
- **delegate to host:** container/process sandbox, no ambient credentials, explicit egress;
- **service to provider:** vault resolution, provider allowlist, budget, rate, and egress policy;
- **module to bus:** admission, per-client rings, authorized event kinds, bounded flow control.

An admitted native bus module is trusted code. The shared arena is cooperative isolation, not a
sandbox. An external WORM witness is required if the threat includes full host compromise.

See [Security](SECURITY.md).

## Deployment shapes

| Shape | Use | Tradeoff |
| --- | --- | --- |
| Standard local Server | Single-user operation with local PostgreSQL and embedding | No KB or Docker-socket access required |
| Managed Server | Browser-managed local embedding and optional synthesis | Requires host Docker-socket access |
| Shared KB | Separate optional knowledge deployment using the same application image | Separate role, Vault, PostgreSQL, and access authority |
| KB fleet | Several capability-declaring KB containers | Target routing path; not integrated in this checkout |
| Local source install | Development and debugging | Host owns dependencies and services |
| Thin client | Developer machine | Needs a reachable Server |

The unified application image selects one role on first boot and cannot run both roles at once.
PostgreSQL and models remain separate service containers.

## Code boundaries

- `src/modules/audit/obs_bus.c`: aimee's embedding of the ouroboros ring, the event transport
  (its own repository; aimee links a release, see [the ring](core/event-bus.md)).
- `src/modules/`: owned C modules and public headers.
- `src/server/`: C resource plane and `/v1` handlers.
- `src/kb/`: KB resource host, knowledge adapters, and public routes.
- `server-go/`: role composition, the generic memory SDK and unavailable adapter, the PostgreSQL provider, domain modules, workflow engine, and Go bus client.
- `runtime-web/`: browser-facing Go service.
- `frontend/`: browser application.
- `api/`: OpenAPI sources and generated SDKs.

[Technical reference](../src/README.md) covers build targets, linkage, tests, and source ownership.
