# Aimee 1.3.0

This release opens the `1.3` series after published `v1.2.2`. `AIMEE_VERSION_SERIES` moved from
`1.2` to `1.3`, so the release process resolved this version as 1.3.0. It is a minor release
because it adds the embedded Linux deployment profile and CLI installer, incremental SSE
streaming across OpenAI and Anthropic upstreams, typed-fact memory extraction with project
isolation, and mid-turn steering for Gemini headless sessions.

## 1.2.x installations upgrade in place

Existing 1.2.x Server and KB deployments upgrade in place on their current volumes. No schema
wipe runs, and stored memory, Vault custody, and Qdrant vectors stay intact. Pull the updated
`compose.yaml` and `compose.kb.yaml` before restarting so each service picks up the new log caps,
`MALLOC_ARENA_MAX=2`, and `aimee-memory-init` synthesis settings. See
[Upgrading](../../UPGRADING.md#upgrade-from-12x).

A 1.1 installation still requires the clean install described in the
[1.2.0 notes](../v1.2.0/RELEASE_NOTES.md).

## Embedded Linux deployment profile and installer

- **Browser chat runs behind a host reverse proxy (#3305).** `aimee-runtime-web` now accepts
  `AIMEE_DEPLOYMENT_PROFILE=embedded` (`--profile embedded`), `AIMEE_WEB_BASE_PATH`,
  `AIMEE_WEB_BIND`, `AIMEE_WEB_NO_TLS`, and `AIMEE_UPSTREAM_URL`. Embedded mode strips appliance
  management chrome and mounts the SPA under the configured base path. Disabling TLS requires a
  loopback bind address so plaintext traffic stays on the host.
- **Linux CLI installer for the embedded subset (#3307).** `install-embedded.sh` installs the
  lightweight embedded runtime onto Linux hosts (`install`, `hookup`, `status`, `uninstall`) from
  an OCI image (`--from-image`), a prebuilt tarball (`--from-tarball`), or a local source tree
  (`--from-source`), or stages into a package rootfs (`--stage-dir`). It excludes full-container
  services (`code-server`, `aimee-wfe`, `aimee-delegate-egress`, `aimee-forwarder`, `aimee-kb*`,
  `ast-grep`, `gh`, workflows, roundtables) and writes a systemd unit (`aimee-embedded.service`).
- **Zero-secret enrollment for host integrators (#3307).** `install-embedded.sh --smoothllm`
  applies the SmoothLLM host preset (`/aimee-app`, `127.0.0.1:8444`, `--non-interactive`,
  `--json`, `--invitation-stdin`), and `aimee remote set --token-stdin` reads enrollment tokens
  from stdin so secrets stay out of `argv` and environment variables.

## Incremental SSE streaming and API parity

- **OpenAI Chat, OpenAI Responses, and Anthropic upstreams stream live (#3273, #3275, #3289).**
  `/v1/chat/completions`, `/v1/responses`, and `/v1/messages` forward deltas as upstream chunks
  arrive, allocate response stream slots before item deltas emit, default omitted
  `delta.tool_calls[].index` values to array position (#3278), and filter subagent tool calls
  inline so live streaming stays active when delegates are configured.
- **Expanded OpenAI API surface (#3272, #3274).** The ingress accepts `max_completion_tokens`,
  maps the `developer` role, serves `GET /v1/models/{id}`, emits chat SSE keepalives during long
  upstream pauses, and exposes per-model `reasoning_effort` across CLI, browser settings, and the
  IR executor.
- **Better error recovery and provider hygiene (#3204, #3206, #3226, #3236, #3258, #3271, #3281).**
  Canonical IR request stages apply uniformly across Anthropic, OpenAI, and Gemini. Anthropic
  ingress reserves output headroom in prompt-too-long checks so clients trigger compaction before
  hitting upstream caps, and skips host policy and memory/persona injection on short classifier
  requests. The OpenAI backend strips Anthropic billing headers, Gemini OpenAI-compat strips
  unsupported fields (`metadata`, `service_tier`, `top_k`) and passes prompts via stdin to avoid
  `E2BIG`, and upstream HTTP 400 errors caused by unreadable media blocks retry once without
  those blocks.

## Gemini headless steering and async OpenCode plugin

- **OpenCode messages ingest while Gemini is busy (#3308).** Sending a message from OpenCode
  while `agy` was executing a turn previously queued without interrupting the active subprocess,
  and the OpenCode plugin blocked Bun's event loop with `Bun.spawnSync`. The generated
  `aimee-worktrees.js` plugin now runs `Bun.spawn` asynchronously, injects a session tag into
  context, and triggers a fast yield request on user messages.
- **Mid-turn yield and per-session `agy --resume` (#3308, #3263, #3269, #3270).** On a new user
  prompt for the same `(principal, session_id)`, `gemini_headless` waits up to 5 seconds for
  in-flight host-bridge tool calls to finish, stops `agy`, caches its `conversation_id`, and
  resumes the next turn with `agy --resume` sending only the latest user message. If resume fails
  before streaming output, it falls back once to a fresh full-transcript turn. OAuth credentials
  and `mcp_config.json` are scrubbed on every exit. The proxy runner pools host-bridge channels
  and retries transient submissions.

## Typed-fact memory, chatlog synthesis, and recall isolation

- **Typed-fact extraction, WAND top-K, and TB-scale storage (`aims-db@879e90c`, #3202, #3203,
  #3205, #3237, #3241, #3243, #3245, #3247, #3290, #3296, #3306).** The vendored `linux-amd64`
  memory bundle updates aims-db to `879e90c`, adding TB-scale storage phases 1 through 5, compact
  v2 posting lists, concurrent read locks, an active `document_jobs` index, typed-fact projection
  with L3-shaped `/v1/native/primitive` rows (UUID `owner_id` and 53-bit positive IDs), WAND
  top-K scoring, quiet Qdrant access logs, and unbounded fixpoint drain with 8 MiB system-commit
  splitting when a grown store revalidates.
- **Higher default ingress budget and non-receipt deadline (#3240, #3264, #3265).** The default
  memory ingress budget rises to **16 KiB**, the non-receipt ingress deadline rises from 500 ms
  to **5000 ms**, unused source-release tickets release cleanly on empty envelopes, and capacity
  overflows degrade cleanly.
- **Whole-session chatlog synthesis and PostgreSQL persistence (#3227, #3232, #3256).** Sessions
  synthesize into deduplicated L3 memories and persist chatlogs in PostgreSQL. Raw turn-to-episode
  dumping is disabled by default (#3280).
- **Project-scoped recall isolation (#3259, #3261, #3276, #3279).** `/v1/memory/recall` and
  `/v1/native/primitive` filter personal recall by resolved project/workspace scope and strip
  harness, verdict, and subagent noise. Background code-index rescans no longer cause recall
  snapshot churn (#3277).
- **Graceful degradation and plain restarts on synthesis swaps (#3256, #3302, #3306).** When the
  memory module is offline, requests degrade cleanly and surface a dashboard alert. Swapping
  `SYNTHESIS_MODEL` or `SYNTHESIS_ENDPOINT` works on a plain `docker compose up -d` restart
  without triggering cascade retraction of historical extracted facts.
- **Less Vault over-redaction (#3201, #3297).** Person-name detection requires word boundaries and
  stops redacting ordinary multi-word proper nouns and technical phrases.

## Storage, WORM audit, and runtime hardening

- **Bounded disk, memory, and code-index framing (#3266, #3267, #3291, #3292, #3293, #3295,
  #3300).** WORM audit logs rotate online with a sealed archive prefix, workspaces use partial
  clones with automatic idle workspace/mirror GC and no nested server worktrees, retired Qdrant
  collections are cleaned up, Compose caps container json-file logs at 50 MB x 3 files, code-index
  stage frames stay under `aimee-memory`'s 1 MiB request cap (16 files / 384 KiB), short
  project/cwd hints resolve to registered index projects, built-in ops dispatch on
  `POST /v1/commands/<method>`, HTTP response truncation and capture/RSS bloat are bounded
  (`MALLOC_ARENA_MAX=2`), and disk alerts warn before volumes fill.
- **Ouroboros ring v0.16.1 (#3238 through #3251, #3298).** Platform, codec, connection, and Go
  network guards consume `ouroboros-ring` `v0.16.1`, retiring 35 in-tree thin shim C files.

## Limits and unchanged artifacts

- Embedded Linux installation is Linux-only and requires either Docker/OCI access (`--from-image`),
  a packaged tarball (`--from-tarball`), or a built source tree (`--from-source`).
- Mid-turn yield applies to Gemini headless (`agy`) sessions identified by a session ID; turns
  without a session ID run to completion as before.
- Synthesis images (`dependencies/synthesis-images.lock.json`, b10219) and embedder images are
  unchanged from 1.2.2.
- Server images remain `linux/amd64` only; thin clients build for Linux (`x86_64`, `arm64`),
  macOS (`universal`), and Windows (`x86_64`).
