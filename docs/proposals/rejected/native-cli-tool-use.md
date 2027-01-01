# Native CLI tool use for Qwen4 and `aimee-native` models

- **State:** rejected
- **Updated for current system:** 2026-12-16
- **Builds on:** [NATIVE_MEMORY_PLUGIN.md](../../NATIVE_MEMORY_PLUGIN.md) (`aimee-native-runtime` 0.3.3) and [native-attention-personas-goals.md](native-attention-personas-goals.md).

This proposal extends `aimee-native` beyond factual memory banks to **native CLI tool use** of Aimee's own tools, targeting **Radiance + vLLM** initially and preserving parity across the platforms, engines, and models already supported by `aimee-native` (Qwen4, Qwen3.8 27B, Gemma4 E2B / E4B / 12B / 26B A4B, Muse Glimmer 1.5 30B, NemoChonk Nano 95B, Inkling 2 Mini, DeepSeek V3 / V3.2 / V4 Flash & Pro, MiniMax M3.1-Flash / M4, and GLM-5.3-Flash / 5.4).

## Why CLI instead of MCP

In Aimee, the CLI is the capability floor (`src/headers/command_registry.h`): every capability exposed on MCP or RPC is reachable as `aimee <group> <verb> ...`, while the server already owns the authoritative command catalog (`cli_command_defs`), dispatch mapping (`cli_dispatch_defs`), and argument specs (`cli_argspec_defs`) served via `GET /v1/cli/manifest`.

Using the CLI surface instead of MCP solves two structural constraints at once:

1. **16k token budget:** The Tier-0 MCP tool surface is ~20.6 KB (~5,150 tokens) raw JSON Schema before any conversation or memory. Auditing Aimee's 79 CLI groups / 240 dispatch rows showed that 94% are aliases, operator/install plumbing, or capabilities already handled natively by Slot 0 (rules/skills/persona) and Slot 2 (native memory). Condensing the default `"agent"` profile to **5 families / 14 verbs** brings Slot 1 down to **`<= 768` tokens** on the wire (~350–450 tokens rendered per model) — reclaiming ~768–1,000 tokens for the active turn window inside **16,384 tokens**.
2. **Zero MCP dependency on the inference host:** An enrolled `aimee-native` host already holds a thin-client profile (`aimee remote set` / `connect-aimee`) and invokes Aimee directly over CLI / typed `/v1` routes without running an MCP bridge or carrying MCP JSON-Schema bloat.

## Configurable `aimee-native` combined budget (default 16,384 tokens)

The native budget applies strictly to **`aimee-native`'s combined native state** (persona/role, native CLI tool bank + exemplars, native memory, speculative prefetch, and any future native slots) — **separate from the LLM's own live conversation context window**.

- **Default combined ceiling:** `16,384` tokens (`AIMEE_NATIVE_DEFAULT_BUDGET_TOKENS`), configurable per deployment via `native_budget_tokens` (and enforced by `server_native_budget_check()`).
- **Hard invariant:** Combined usage across all active `aimee-native` slots can **never** exceed the configured ceiling; assembly fails closed if the sum exceeds the budget.

| Native Slot | Typical Allocation (under 16k default) | Lifecycle & Caching |
| --- | ---: | --- |
| **Slot 0 — Persona / Role / Active Goal bank** | `<= 4,096` | Static; warm-cached across turns |
| **Slot 1 — Native CLI Tool Bank + Exemplars** (`POST /v1/native/tools`) | `<= 768` wire (`~350–450` rendered + `~120` exemplars) | Static; invalidated only when `generation` or `digest` changes |
| **Slot 2 — Native Memory + Speculative Prefetch** (`POST /v1/native/primitive` + local index hints) | Remainder up to configured ceiling (`~11,500+` under 16k) | Dynamic per-turn / per-query |
| **Combined `aimee-native` total** | **`<= 16,384` (configurable)** | Enforced end-to-end across KV and recurrent state |

### Model-level requirements (Qwen4, Qwen3.8, Gemma4)

1. **In-distribution tool emission (1 native tool + CLI bank):** Each model adapter declares **one** native tool function (`aimee_cli(command, args)`, ~90 tokens) in its native special-token tool envelope (`<tool_call>` for Qwen4/Qwen3.8; `<|tool_call>` for Gemma4) and places the condensed CLI catalog in Slot 1. The server emits only minimal structured JSON (`cmd`, `group`, `verb`, `usage`, `summary`, `execution`) — zero pre-rendered prose — so each model adapter renders the optimal layout for its own chat template and attention geometry.
2. **Qwen4 3:1 hybrid stack (Gated DeltaNet + QSA):**
   - 75% GDN layers hold fixed-size gated recurrent state; placing **Slot 0 → Slot 1 → Slot 2** lets Radiance/vLLM checkpoint `(GDN_state, QSA_KV)` at the end of Slot 1 and reuse it across turns with zero re-prefill.
   - 25% QSA layers use 4-token micro-blocks with top-K sparse block selection (~512 blocks). At ~400 tokens (~100 micro-blocks), Slot 1's QSA KV blocks should be **pinned / always-attended** so sparse selection never drops CLI flag syntax when user phrasing does not lexically match a flag name.
3. **Gemma4 sliding-window parity:** Local layers stop seeing Slot 1 once active turns exceed the local window; keeping Slot 1 under 512 tokens prevents global-layer attention dilution across E2B/E4B/12B/26B.
4. **Loop hygiene:** Decode internally with `skip_special_tokens=False`, stop immediately on `</tool_call>` / `<tool_call|>`, prune completed hop `<think>` / `<|channel>thought` blocks from live context (preserving full reasoning in Aimee's trajectory log), and project/cap `runtime_read` `--json` stdout to `<= 1,024` tokens.

## Condensed 5-family / 14-verb `"agent"` floor

| Family | Verbs & `usage` | Execution | Rationale |
| --- | --- | --- | --- |
| **`index`** | `find <symbol>`, `hybrid "<phrase>"`, `callers <symbol>`, `structure <file>`, `span <file> [start] [end]`, `blast-radius <file>` | All 6 `runtime_read` | Exact symbol lookup, phrase search, call graph, file outline, bounded line-range read, and blast radius without shell grep bloat. |
| **`memory`** | `search <query>`, `get <id>`, `store <key> <value>`, `supersede <id>` | `search`, `get`: `runtime_read`<br>`store`, `supersede`: `passthrough` | Slot 2 already handles per-turn recall; drops 18 ops/alias verbs (`read`, `recall`, `show`, `benchmark`, `embed`, `hygiene`, etc.). |
| **`git`** | `<status\|diff\|log\|add\|commit\|push\|sync\|branch\|switch\|merge\|rebase\|pr\|verify> [args]` | `passthrough` | Works identically to today's server/session-worktree `aimee git` surface (including `verify`). |
| **`delegate`** | `<role> "<prompt>"`, `status <job_id>` | `<role>`: `passthrough`<br>`status`: `runtime_read` | Offloads heavy/long-context work to specialist delegates and polls status; drops `jobs`/`job`/`agent`/`model`/`roles`. |
| **`help`** | `<group>` | `runtime_read` | Escape hatch to inspect any non-floor group (`kb`, `notes`, `skill`, `roundtable`, `workflow`, etc.) on demand. |

## Hybrid execution split & authority invariant

Aimee classifies every exported CLI command from `server_capability_for_method()` against `CAPS_READ_ONLY` (`src/headers/server.h`):
- **`runtime_read`** — strictly side-effect-free read-only commands executed by `aimee-native-runtime` via enrolled `aimee ... --json` (bounded hops, bounded stdout, re-authorized on every call by `aimee-server`).
- **`passthrough`** — all mutating, execution, delegation, and `git` commands returned as native `tool_calls` to Aimee / the caller so worktree guards, `fsnap` turn snapshots, and governed action verification remain authoritative.
- **Authority invariant:** The Native CLI Tool Bank only teaches command syntax and summaries; **it never grants execution authority**.

## Aimee server wire contract (`POST /v1/native/tools`)

Implemented in `src/server/server_native_tools.{h,c}` and wired at `POST /v1/native/tools` (`CAP_SESSION_READ`):

- **Request JSON (all fields optional, must be a JSON object):**
  - `profile`: `"agent"` (default when `tier`/`groups` omitted), `"core"`, or `"all"`.
  - `tier`: `"core"` or `"all"` (optional explicit tier selector; `admin` excluded).
  - `groups`: optional array of CLI group names to scope the bank.
  - `limit_tokens`: integer in `[1, 2048]`, default `768` for `"agent"` and `1536` otherwise.
  - `include_passthrough`: boolean, default `true`.
- **Response JSON (`200 OK`):**
  ```json
  {
    "schema": 1,
    "surface": "cli",
    "profile": "agent",
    "generation": 12,
    "digest": "sha256:...",
    "budget_tokens": 768,
    "token_estimate": 620,
    "truncated": false,
    "commands": [
      {
        "cmd": "aimee index span",
        "group": "index",
        "verb": "span",
        "method": "index.span",
        "usage": "<file> [start] [end]",
        "summary": "Read line range",
        "tier": "agent",
        "execution": "runtime_read"
      }
    ]
  }
  ```
- **Fail-closed validation:** Non-object body, unknown `profile`/`tier`, malformed `groups`, or out-of-range `limit_tokens` return `400`. Conflicting duplicate `(group, verb)` entries in the underlying dispatch table refuse export (`502`).

## Six effectiveness mechanisms for local LLMs

Implemented across `src/server/server_native_tools.{h,c}`, `src/server/server_native_runtime_helpers.{h,c}`, and `scripts/native_cli_distill.py`:

1. **Triggered CFG / EBNF grammar (`grammar_ebnf`):** `server_native_tools_grammar_ebnf()` compiles a deterministic EBNF/GBNF grammar directly from the projected `commands[]` so Radiance + vLLM (`xgrammar`/`llguidance`) can activate constrained decoding lazily after `<tool_call>` / `<|tool_call>` — eliminating hallucinated verbs and flags with zero overhead on prose or `<think>`.
2. **Model-native output shaping & self-correcting error receipts:** `server_native_shape_tool_output()` strips `null`/empty fields and noisy audit/envelope keys (`request_id`, `trace_id`, `provenance`, `embedding`, etc.) while preserving anchored spans and capping `<tool_response>` to `<= 1,024` tokens; `server_native_format_cli_error()` returns `{error, usage?, did_you_mean?}` via edit-distance matching so local models recover in 1 hop.
3. **Zero-cost speculative prefetch (`server_native_extract_prefetch_hints()`):** Deterministically extracts file paths, backticked identifiers, and `snake_case`/`CamelCase` symbols from the user prompt (<1 ms, zero LLM cost) for bounded local-index lookup into Slot 2, skipping 1–2 discovery hops.
4. **Canonical few-shot exemplars (`exemplars[]`):** 3 ultra-short structured examples (~120 tokens rendered per model) demonstrating code discovery (`index hybrid` → `index span`), targeted memory lookup (`memory search`), and session `git` passthrough.
5. **Runtime loop, deduplication & budget guardrails (`loop_policy` + `server_native_loop_check()` + `server_native_budget_check()`):** Enforces configurable combined `aimee-native` ceiling (default 16,384), hop caps (`max_hops: 3`), exact-call deduplication with redirect messages, completed-hop `<think>` pruning, and model-specific stop tokens.
6. **`aimee.trajectory.v2` distillation (`scripts/native_cli_distill.py`):** Converts verified-success `aimee.trajectory.v2` exports into model-native training JSONL for Qwen4 / Qwen3.8 / Gemma4 — supporting both rank 8–16 LoRA SFT (`--mode lora`) and first-hop Slot-1 soft-prompt calibration (`--mode soft-prompt`).

## Engine & model-plugin deliverables (`aimee-native` / Radiance + vLLM)

1. **Engine backend parity (Radiance + vLLM):** 3-slot prefix bank lifecycle (`persona` → `cli_tools` → `memory`) behind a shared engine backend trait covering Radiance and vLLM on the existing `aimee-native` Linux x86-64 / CPython 3.12 / glibc 2.39+ / ROCm + CUDA stacks.
2. **Qwen4 native adapter (`aimee-qwen4-*`):** Single `aimee_cli` native tool declaration + QSA Slot 1 pinning + GDN/QSA Slot 1 checkpointing + `qwen4` tool/reasoning parsing + bounded `runtime_read` CLI loop.
3. **Existing `aimee-native` model parity:** Same `/v1/native/tools` contract and hybrid dispatcher for `aimee-qwen3-8-27b` and `aimee-gemma4-{e2b,e4b,12b,26b}`, differing only in each adapter's native tool template and state-capture layout.

## Acceptance criteria

- `POST /v1/native/tools` with `{}` returns the 5-family / 14-verb `"agent"` profile strictly within `768` wire tokens (`truncated: false`), with `usage` hints, `git` as `passthrough`, zero MCP schemas, and deterministic `sha256:` digest.
- Cold and warm Slot 1 Tool Bank reuse passes on **Radiance + vLLM** for Qwen4 without re-prefilling Slot 0/1 when only Slot 2 (Memory Bank) or the user prompt changes.
- End-to-end 16k budget enforcement across persona + CLI tool bank + memory bank + up to 3 `runtime_read` CLI hops + 2,048-token output headroom.
- Mutating, delegation, and `git` calls are never executed inside `aimee-native-runtime`; they pass through cleanly to Aimee.
- Revoking a capability on `aimee-server` causes in-runtime `runtime_read` execution to fail closed with zero silent fallback.

## Rejection note (2027-01-01)

- **State:** rejected
- **Reason:** Targets external GPU inference runtimes (Radiance + vLLM + aimee-native-runtime plugin) and out-of-repo Qwen4/Gemma4 model adapters.
