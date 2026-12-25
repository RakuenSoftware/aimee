# Proposal: front-end development module: runtime UI verification and design/visual QA

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Review status:** Roundtable-approved (rev 3, 2026-07-23), updated for the Go-module + `execution-policy` + `sandbox` + `egress` architecture.
- **Author:** JBailes
- **Date:** 2026-07-23
- **Scope:** Give Aimee a first-party front-end *development* loop — drive a running UI, review its design, verify behavior, and capture tamper-evident evidence for apps Aimee itself builds and deploys. Not a general open-web browsing capability.
- **Charter roles:** Execute (drive a real browser against a running app), Persist (every navigation, action, fix-change, and screenshot is a prev-hash-linked content-addressed evidence record), Review (isolation domain, per-run ephemerality, capability scope, and inbound-injection containment are load-bearing).

## Thesis

Aimee can build and deploy front-end applications, but cannot *see* whether what it built renders or behaves correctly in a real browser. Unit tests miss off-screen buttons, broken focus states, and poor layout. Closing **build → review running UI → verify behavior → prove with tamper-evident evidence** against Aimee-built allowlisted targets is a bounded, high-value optional module.

## Current codebase grounding and Module Doctrine ownership

Under the Module Doctrine ([`docs/ARCHITECTURE.md`](../../ARCHITECTURE.md)), policy, capability-tier enforcement, sandbox posture verification, and governed outbound HTTP belong in Go modules — **not** new policy code in C:

- **Policy spine (`execution-policy` + legacy `computer_use.c` adapter):**
  - `src/server/computer_use.c` (wired through `src/server/agent/agent_policy.c` and `src/server/agent/agent_tools.c`) currently provides a default-off deterministic guard for external browser/computer-use MCP tools (16-entry domain allowlist, screenshot/password approval, outbound sensitive-text redaction), but has **no capability-tier binding**.
  - **Target ownership:** Move the closed seven-verb capability-tier policy (`observe` vs. `interact`), allowlist evaluation, and redaction decisions into Go `execution-policy` (`server-go/modules/execution-policy/`, `docs/modules/execution-policy.md`), consuming the immutable invocation capability set from [`capability-scoped-agent-execution.md`](capability-scoped-agent-execution.md) and posture tiers from [`governance-policy-surface-and-posture.md`](governance-policy-surface-and-posture.md). `src/server/computer_use.c` becomes a thin mechanical adapter calling `execution-policy` over the event bus.
- **Isolation & egress (`sandbox`, `delegates`, `egress`):**
  - Go `sandbox` (`server-go/modules/sandbox/`) and Go `delegates` (`server-go/modules/delegates/`, `docs/modules/delegates.md`) already enforce `--network none`, exact mount modes, and credentialless environments with a sole bus/proxy socket ([`delegate-sandbox-aimee-sole-egress.md`](../done/delegate-sandbox-aimee-sole-egress.md)).
  - Go `egress` (`server-go/modules/egress/`, principal `32`, `docs/modules/egress.md`) owns governed outbound HTTP with DNS pinning and destination policy; the browser executor's socket-bound forward proxy routes allowlisted target fetches through `egress` rather than opening direct host sockets.
- **Tamper-evident evidence (`audit` / WORM):**
  - Per-step evidence chains and content-addressed blobs integrate with Aimee's existing WORM evidence architecture (`docs/WORM_WORKER.md`, `docs/modules/audit.md`, `server-go/modules/observability/` for count-only metrics).

What remains absent (and is delivered by this proposal):
1. Capability-tier binding over a closed seven-verb browser enum in Go `execution-policy`.
2. A first-party, per-run ephemeral Chromium executor in a hostile-isolation `--network none` sandbox with zero CDP passthrough.
3. Deterministic inbound-injection containment (datamarking) on all page content.
4. Runtime UI verification, design/visual QA, and visual regression tied to worktree-owning delegates.

## Foundation: Go `execution-policy` seven-verb contract + evidence chain

1. **Accessibility-tree ref contract:** Actions target sequential refs (`@e1`, `@e2`) derived from the accessibility tree and invalidated on every navigation; stale refs fail loudly.
2. **Closed seven-verb capability-tier binding (in Go `execution-policy`):**
   - *`observe` tier:* `navigate` (allowlist-only), `snapshot` (accessibility tree → refs; META), `read` (fenced page content), `screenshot` (META), `back`.
   - *`interact` tier:* `observe` set **plus** `click`, `fill`.
   - Exhaustive dispatch with no default arm and no eighth/implicit verb; a unit test fails closed if any verb lacks a tier mapping.
3. **Per-step prev-hash-linked evidence chain:**
   - `kind: "step"`: `{run_id, step_seq, kind, verb, url, ref, arg_digest, blob_hash, prev_step_hash, ts}`
   - `kind: "change"` (for M3 fixes): `{run_id, step_seq, kind, commit_id, diff_manifest_hash, prev_step_hash, ts}`
   - `record_hash = SHA-256(canonical_pack(fields including prev_step_hash))`. Screenshots, accessibility snapshots, and diff manifests are stored as content-addressed blobs; metrics carry counts only.

## Modules

### M1: Per-run ephemeral browser executor (optional module)

- **Per-run lifecycle:** One isolated executor instance per `run_id`, destroyed at run end. Session state (cookies, tabs, `localStorage`, `IndexedDB`, service workers) persists within a run and is completely wiped across runs.
- **Hostile-isolation sandbox (`--network none`):** Managed via Go `sandbox` posture verification — no network interface at all (WebRTC, DoH, QUIC, and DNS-prefetch fail closed by kernel boundary, reinforced by Chromium launch flags). Legitimate fetches traverse the single Unix socket through governed `egress` + `execution-policy` domain allowlist.
- **No CDP passthrough:** Internal Chromium control uses CDP, but no agent-supplied string reaches a CDP method name. Methods outside the fixed per-verb set (`Page.printToPDF`, arbitrary `Page.captureScreenshot` clip/full-page overrides, `Network.setBlockedURLs`, `Page.setBypassCSP`, file chooser) are unreachable.

### M2: Inbound-injection containment (hard gate on M1 output)

- **Architectural containment:** An injected `observe`-tier agent held to the allowlist has no Vault access and no `interact`/write verbs.
- **Deterministic datamarking:** All `read`/`snapshot` page output is fenced as untrusted data with hidden/off-screen elements stripped before reaching any model. Worktree source-file reads are explicitly excluded from datamarking as Aimee-trusted inputs.
- **No cross-run persisted injection:** Per-run storage wipe prevents `localStorage`/service-worker persistence across runs.
- **Telemetry-only classifier:** An optional local injection classifier records count-only metrics and audit telemetry without acting as a safety boundary.

### M3: Runtime UI verification and design/visual QA

- **Fix authority stays with the worktree delegate:** The executor never edits source. Fixes are applied solely by the worktree-owning delegate under existing attention-guard and `execution-policy` controls.
- **Verifiable find → fix → verify chain:** Before-state `step` records → `kind: "change"` record (`commit_id` + `diff_manifest_hash`) → after-state `step` records form one reconstructable chain.
- **Design review & visual regression:** Evaluates information architecture, interaction states, click targets, accessibility, responsiveness, and visual polish; stores content-addressed baseline blobs to detect drift.

### Cookie/storage hygiene and audit

- All cookies/storage reset per run; cookie/storage values never enter evidence records or metrics; audit distinguishes operator-approved `interact` logins from page-originated navigation.

## Non-goals (v1)

- **No open-web interactive browsing/research:** M1's executor is strictly for allowlisted Aimee-built/deployed targets (read-only open-web fetch belongs to `web_read`).
- **No design-to-code generation** and **no speculative browser-interaction replay caching**.

## Ordering

`Foundation (Go execution-policy 7-verb tier binding + refs + evidence chain)` → `M1 (ephemeral --network none Chromium executor via sandbox + egress)` → `M2 (deterministic datamarking + per-run wipe)` → `M3 (runtime verification + design/visual QA via worktree delegate)`.

## Acceptance criteria

1. **Seven-verb tier binding:** Exhaustive Go `execution-policy` unit tests prove `observe`-tier agents are denied `click`/`fill`, fail closed on unknown/unmapped verbs, and preserve existing `computer_use` allowlist, approval, and outbound redaction semantics without duplicating policy in C.
2. **Per-run ephemerality & isolation:** Integration tests prove one executor per `run_id` with zero cookie/`localStorage`/`IndexedDB`/service-worker survival across runs, `--network none` with WebRTC/DoH/QUIC failing closed, all legitimate fetches traversing governed `egress` + domain allowlist, and zero CDP methods reachable beyond the fixed seven-verb set.
3. **Tamper-evident chain:** Every browser step emits `kind: "step"` and every M3 fix emits `kind: "change"` linked via `prev_step_hash`; tests reconstruct and verify the full `before → change → after` chain and content-addressed blobs while confirming zero cookie/storage values in evidence or metrics.
4. **Ref invalidation & datamarking:** Stale `@eN` refs fail loudly after navigation; no `read`/`snapshot` page output reaches a model without datamarking; worktree source reads are excluded; an injected `observe`-tier agent cannot execute `interact` or off-allowlist actions.
5. **M3 end-to-end loop:** A find→fix→verify run applies the fix strictly through the worktree-owning delegate + attention guard, binds `commit_id` + `diff_manifest_hash` into the chain, emits a screenshot-backed design report, and flags visual regression against a stored baseline.
6. **Sanitizer & fuzz release gates:** Go `-race`, C ASAN+UBSAN on adapter surfaces, isolation/egress boundary tests, and fuzz harnesses on URL/HTML/accessibility-snapshot/JS-bridge parsers pass as part of the release gate.
