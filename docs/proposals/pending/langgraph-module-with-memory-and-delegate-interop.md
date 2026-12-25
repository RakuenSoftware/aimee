# Proposal: A Python module that seats LangGraph graphs on aimee's memory and delegates

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Author:** JBailes
- **Date:** 2026-08-29
- **Companion contract:** [`docs/architecture/langgraph-module.md`](../../architecture/langgraph-module.md)
- **Charter roles:** Execute (graph nodes dispatch through the existing `delegate-invocation` stage), Persist (graph reads and writes cross the `memory` module's write and recall gates), Review (the module adds no authorization path of its own; it consumes the ones that exist).

## Thesis

LangGraph provides graph orchestration and a large ecosystem, but its built-in durable state is a per-thread checkpointer meant only to resume a run. It has no structured extraction, contradiction detection, decay, PII recall gate, or confidence tiering.

Aimee already implements those capabilities behind supervised event-bus stages:

- Go `memory` (`server-go/modules/memory/`, `docs/modules/memory.md`) serves `write` (`5890`), `extract_index` (`5889`), `retrieve` (`5892`), `reranking` (`5893`), and `embedding` (`5891`).
- Go `delegates` (`server-go/modules/delegates/`, `docs/modules/delegates.md`) serves the version-2 `delegate-invocation` execution contract consumed by `aimee-wfe` and `roundtable`.

An optional Python process module trades one for the other: it adds no new core capability to Aimee, but lets existing LangGraph graphs run inside Aimee's memory, delegate, and audit boundaries.

## Current codebase grounding and Module Doctrine alignment

Under the Module Doctrine ([`docs/ARCHITECTURE.md`](../../ARCHITECTURE.md)):

- **No direct sockets or external network calls:** A LangGraph module process must never bind an HTTP port or dial external endpoints directly. Every governed action crosses the local POSIX shared-memory event bus:
  - memory recall/write/reranking/embedding via `memory` (`5890`–`5893`);
  - agent execution via `delegates` (`delegate-invocation` v2);
  - any direct outbound HTTP/LLM call (if a graph node invokes a model rather than a delegate) **must** traverse Go `egress` (principal `32`, event kinds `12289`–`12295`, `docs/modules/egress.md`), never Python `httpx`/`requests` to the open network.
- **Process containment for Python dependencies:** LangGraph/LangChain's transitive dependency tree is large and fast-moving. Placing it in a supervised optional module process (`AIMEE_MODULE_LANGGRAPH=0|1`, default off) means it holds no Vault material, resolves no host workspace, opens no database, and has blast radius strictly bounded by its principal ref's event-kind grants.
- **Single canonical tool-argument shape:** `tool_args_canonicalize` (`src/headers/tool_args_coerce.h`) is already the single canonicalizer used in `src/server/agent/posix_agent_runtime.c` and `src/server/agent_runtime.c`. If a graph node runs a direct tool loop instead of calling `delegates`, it must canonicalize arguments identically before `execution-policy` authorization so policy and execution never see divergent shapes.

## What the module owns

Graph definition, graph execution, and translation between LangGraph nodes and Aimee event-bus calls. Nothing else.

It does **not** own authorization, credentials, workspaces, worktrees, storage, or audit persistence. Every refusal or failure semantic from `memory` (`write` deferral, `retrieve` fail-closed withholding, `reranking` missing-tier omission) and `delegates` (malformed handoff verdict) must surface to the node as an error rather than being swallowed as empty success.

## State split: checkpointer vs. memory

- **Resumption state (mechanical):** `lifecycle_work_item` when invoked as a workflow item, or LangGraph's own checkpointer otherwise (holding per-thread messages, node outputs, and pending writes).
- **Curated memory (node capability):** Explicit recall via `retrieve` (`5892`) + `reranking` (`5893`) and explicit fact writes via `write` (`5890`). Checkpoints must **never** be piped into `write` (`5890`), because the typed-fact write gate exists to adjudicate curated semantic facts, not superstep transcript snapshots.

## Attaching from Python

The event bus is a POSIX shared-memory bus attached via a local `SOCK_SEQPACKET` handshake (`src/core/README.md`). External modules link the `aimee-core-event-bus-client` archive (attach, wire, region, and ring contracts without host-side routing or arena allocation).

The Python module binds `aimee-core-event-bus-client` via `cffi`. Because every shipping module today is Go or C, **proving a clean `cffi` attach + single round-trip against an existing bus stage is Stage 1** and must succeed before allocating a permanent principal ref in `tests/baselines/modules/canonical-inventory.yaml`.

## Staging

1. **Stage 1 — Python bus attach spike (decision gate):** Build the `cffi` binding over `aimee-core-event-bus-client` and prove one authenticated round-trip against an existing bus stage with no LangGraph dependency and no principal-ref allocation yet.
2. **Stage 2 — Memory node capabilities:** Expose LangGraph node helpers for `retrieve` (`5892`), `reranking` (`5893`), and `write` (`5890`) that preserve and surface each stage's failure/deferral semantics verbatim.
3. **Stage 3 — Delegate node interop:** Expose a LangGraph node wrapper over `delegates` (`delegate-invocation` v2), keeping workflow/worktree lifecycle strictly caller-side.
4. **Stage 4 — Registration, packaging, and toggle:** Allocate the principal ref in `tests/baselines/modules/canonical-inventory.yaml`, add `src/modules/langgraph/module.yaml`, `docs/modules/langgraph.md`, Make/CMake + `module-runtime` supervision for the Python runtime, `AIMEE_MODULE_LANGGRAPH=0|1` optional toggle, and examples demonstrating the checkpointer-vs-memory split.

## What would invalidate this approach

If real LangGraph workloads consistently require writable worktrees and Git source authority inside graph nodes rather than delegating bounded work through `delegate-invocation`, this module would risk becoming a second workflow engine competing with `aimee-wfe`. In that case, external LangGraph graphs should remain outside Aimee and invoke `/v1` or MCP APIs instead.

## Acceptance criteria

1. **Stage 1 proof:** A `cffi` Python client over `aimee-core-event-bus-client` attaches to the local bus host, completes a round-trip against an existing stage, handles timeout/cancellation/fragmentation cleanly, and passes under CI before any principal ref is allocated.
2. **Fail-closed memory semantics:** Integration tests prove `write` (`5890`) deferral, `retrieve` (`5892`) fail-closed withholding, and `reranking` (`5893`) missing-tier omission are surfaced as explicit node errors, never silently converted to empty success or `low` confidence.
3. **Delegate interop & boundary:** A LangGraph node invokes `delegates` (`delegate-invocation` v2) and returns the bounded result without accessing host credentials, workspaces, or direct sockets; outbound network calls from the Python process are blocked/verified to route only through `egress` (principal `32`) or `delegates`.
4. **Optionality & registration:** With `AIMEE_MODULE_LANGGRAPH=0` (or omitted from build), no Python module process starts and all core Server/WFE journeys pass; when enabled, `module.yaml` (`ownership_complete: true`), `canonical-inventory.yaml`, `docs/modules/langgraph.md`, and `scripts/validate_module_process_contracts.py` pass cleanly.
