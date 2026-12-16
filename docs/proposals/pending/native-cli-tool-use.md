# Native CLI tool use for Qwen4 and `aimee-native` models

- **State:** pending
- **Updated for current system:** 2026-12-16
- **Builds on:** [NATIVE_MEMORY_PLUGIN.md](../../NATIVE_MEMORY_PLUGIN.md) (`aimee-native-runtime` 0.3.3) and [native-attention-personas-goals.md](native-attention-personas-goals.md).

This proposal extends `aimee-native` beyond factual memory banks to **native CLI tool use** of Aimee's own tools, targeting **Radiance + vLLM** initially and preserving parity across the platforms, engines, and models already supported by `aimee-native` (Qwen4, Qwen3.8 27B, and Gemma4 E2B / E4B / 12B / 26B A4B).

## Why CLI instead of MCP

In Aimee, the CLI is the capability floor (`src/headers/command_registry.h`): every capability exposed on MCP or RPC is reachable as `aimee <group> <verb> ...`, while the server already owns the authoritative command catalog (`cli_command_defs`), dispatch mapping (`cli_dispatch_defs`), and argument specs (`cli_argspec_defs`) served via `GET /v1/cli/manifest`.

Using the CLI surface instead of MCP solves two structural constraints at once:

1. **16k token budget:** The Tier-0 MCP tool surface is ~20.6 KB (~5,150 tokens) raw JSON Schema before any conversation or memory. A compact CLI command bank (`aimee <group> <verb>` + concise summary + execution mode) fits cleanly under `<= 1,536` tokens (hard cap `2,048`), leaving room for persona, native memory, multi-turn history, and generation inside a **16,384-token** total window.
2. **Zero MCP dependency on the inference host:** An enrolled `aimee-native` host already holds a thin-client profile (`aimee remote set` / `connect-aimee`) and invokes Aimee directly over CLI / typed `/v1` routes without running an MCP bridge or carrying MCP JSON-Schema bloat.

## Hard 16,384-token budget contract

Everything — static conditioning, CLI tool bank, native memory bank, active turns, hybrid read-tool results, and reasoning/output — must fit inside **16,384 tokens** with real attention + recurrent state accounting:

| Prefix / Window Slot | Hard Cap (tokens) | Lifecycle & Caching |
| --- | ---: | --- |
| **Slot 0 — System + Persona / Role bank** | `<= 1,024` | Static; warm-cached across turns |
| **Slot 1 — Native CLI Tool Bank** (`POST /v1/native/tools`) | `<= 2,048` (default `1,536`) | Static; invalidated only when `generation` or `digest` changes |
| **Slot 2 — Native Memory Bank** (`POST /v1/native/primitive`) | `<= 1,536` (default `1,024`, max 32 rows) | Dynamic per-turn / per-query |
| **Active conversation + hybrid `runtime_read` rounds** | `~9,728` | Active turn window; each in-runtime read result capped (`<= 1,024` tokens, max 3 hops) |
| **Reasoning + Output / `tool_calls` headroom** | `2,048` | Model reasoning + final answer or pass-through tool call |
| **Total** | **16,384** | Enforced end-to-end across KV and recurrent state |

### Prefix ordering for hybrid recurrent models

Qwen4 (Gated DeltaNet + Qwen Sparse Attention) and Qwen3.8 (hybrid attention + recurrent) maintain order-dependent recurrent state. Placing the rarely changing **Persona (Slot 0) + CLI Tool Bank (Slot 1)** *ahead* of the dynamic **Memory Bank (Slot 2)** allows Radiance and vLLM adapters to reuse the prepared static recurrent + KV prefix across turns and only re-prefill the Memory Bank and active turn.

## Hybrid execution split (server-declared)

Aimee classifies every exported CLI command from its authoritative method capability table (`server_capability_for_method` in `src/server/server_auth.c` against `CAPS_READ_ONLY` in `src/headers/server.h`) and stamps each entry with an explicit `execution` mode so the inference runtime never guesses:

- **`runtime_read`** — strictly read-only, side-effect-free CLI commands whose required capabilities are a subset of `CAPS_READ_ONLY` (for example `aimee memory search`, `aimee memory get`, `aimee memory list`, `aimee index find`, `aimee index hybrid`, `aimee index callers`, `aimee index structure`, `aimee index span`, `aimee notes search`, `aimee rules list`, `aimee skill list`).
  - `aimee-native-runtime` may execute these directly via the enrolled `aimee` CLI (with `--json`) or the matching `/v1` route in a bounded loop (max 3 hops, `<= 1,024` tokens per result, live 16k budget check before every hop).
  - Every invocation is still re-authorized by `aimee-server` using the enrolled thin-client credential.
- **`passthrough`** — all mutating, execution, delegation, git, workspace, session-control, or admin commands (anything requiring capabilities outside `CAPS_READ_ONLY`, or routed through `mcp.call` / `tool.execute`).
  - `aimee-native-runtime` never executes these locally; it emits them as structured native tool calls back to Aimee / the caller so Aimee's session/worktree guards, `fsnap` turn snapshots, and governed action verification remain authoritative.

### Authority invariant

The Native CLI Tool Bank only encodes command syntax and summaries; **it never grants execution authority**. Revoking a capability on `aimee-server` immediately denies subsequent `runtime_read` calls and changes the exported catalog digest on the next selection.

## Aimee server wire contract (`POST /v1/native/tools`)

Implemented in `src/server/server_native_tools.{h,c}` and wired at `POST /v1/native/tools` (`CAP_SESSION_READ`):

- **Request JSON (all fields optional, must be a JSON object):**
  - `tier`: `"core"` (default) or `"all"` (includes `advanced` tier; `admin` tier is excluded from native tool banks by default to protect the 16k budget and least-privilege posture).
  - `groups`: optional array of CLI group names (e.g. `["memory", "index", "notes"]`) to scope the bank further.
  - `limit_tokens`: integer in `[1, 2048]`, default `1536` (hard cap `AIMEE_NATIVE_TOOLS_MAX_TOKENS = 2048`).
  - `include_passthrough`: boolean, default `true` (`false` exports only `runtime_read` commands for autonomous read-only chat profiles).
- **Response JSON (`200 OK`):**
  ```json
  {
    "schema": 1,
    "surface": "cli",
    "generation": 12,
    "digest": "sha256:...",
    "budget_tokens": 1536,
    "token_estimate": 612,
    "truncated": false,
    "commands": [
      {
        "cmd": "aimee memory search",
        "group": "memory",
        "verb": "search",
        "method": "memory.search",
        "summary": "Search stored memory",
        "tier": "core",
        "execution": "runtime_read"
      }
    ]
  }
  ```
- **Fail-closed validation:**
  - Non-object request body, unknown `tier`, non-string `groups` entries, or out-of-range `limit_tokens` return `400`.
  - Conflicting duplicate `(group, verb)` definitions refuse export (`502`).
  - Entries are deduplicated deterministically and budgeted strictly within `limit_tokens` (4 bytes/token ceiling, UTF-8 safe).

## Engine & model-plugin deliverables (`aimee-native` / Radiance + vLLM)

1. **Engine backend parity (Radiance + vLLM):**
   - Implement the 3-slot prefix bank lifecycle (`persona` → `cli_tools` → `memory`) behind a shared engine backend trait covering **Radiance** and **vLLM** (Linux x86-64, CPython 3.12, glibc 2.39+, ROCm and CUDA stacks already qualified by `aimee-native`).
   - Account for real KV + recurrent state sizes (e.g., Qwen4 Gated DeltaNet + QSA, Qwen3.8 recurrent, Gemma4 KV-only) against the 16k token and device memory budgets.
2. **Qwen4 native adapter (`aimee-qwen4-*`):**
   - Render the canonical `commands[]` list from `POST /v1/native/tools` into Qwen4's native tool-declaration template paired with `--enable-auto-tool-choice --tool-call-parser qwen4 --reasoning-parser qwen4`.
   - Parse emitted native CLI tool calls into `{cmd, argv}` invocations; dispatch `runtime_read` calls through the enrolled `aimee` CLI (`--json`) with bounded output and hop limits; return `passthrough` calls directly to Aimee / the caller.
3. **Existing `aimee-native` model parity:**
   - Reuse the exact same `/v1/native/tools` export and hybrid dispatcher for `aimee-qwen3-8-27b` and `aimee-gemma4-{e2b,e4b,12b,26b}`, differing only in each adapter's native tool-declaration template and state-capture layout.

## Acceptance criteria

- `POST /v1/native/tools` returns a deterministic, SHA-256-digested, generation-stamped CLI catalog strictly within `limit_tokens <= 2048`, with zero MCP tool schemas and accurate `runtime_read` vs `passthrough` classification derived from `server_capability_for_method`.
- Cold and warm Tool Bank reuse passes on **Radiance + vLLM** for Qwen4 without re-prefilling Slot 0/1 when only Slot 2 (Memory Bank) or the user prompt changes.
- End-to-end 16k budget enforcement: persona + CLI tool bank + memory bank + up to 3 `runtime_read` CLI hops + 2,048-token output headroom never exceeds 16,384 tokens.
- Mutating/exec/delegation CLI calls are never executed inside `aimee-native-runtime`; they are returned cleanly as `passthrough` tool calls to Aimee.
- Revoking a capability on `aimee-server` causes in-runtime `runtime_read` execution to fail closed with zero silent fallback.
