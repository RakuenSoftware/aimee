# Proposal: Delegate sandbox image customization — remaining runtime modes, multi-ecosystem pre-bake, and cache CLI

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Author:** JBailes (original 2026-07-16; refreshed 2026-12-11 to reflect shipped Phases 1–4 and partial Phases 5–6)
- **Related:** `docs/modules/sandbox.md`, [`delegate-sandbox-aimee-sole-egress.md`](../done/delegate-sandbox-aimee-sole-egress.md).
- **Charter roles:** Enforce / Constrain-Verify.

## Current codebase baseline (what already shipped)

Most of the original 2026-07-16 specification is **already shipping** in the codebase:

- **Phase 1 (sandbox escape fix — done):** Code execution routes into the `--network none` container provider (`WS_PROVIDER_CONTAINER`).
- **Phases 2–3 (declared image resolution & build-from-spec — done):** `src/modules/delegates/delegate_sandbox_image.c` and `server-go/modules/delegates/sandboximage.go` resolve `.aimee/project.yaml`, per-workspace config, and global `delegate_sandbox_image` (`image:`, `from:` + `packages:`, `dockerfile:`) with content-hash image tags (`aimee-sbx:<hash>`) and build locking.
- **Phase 4 (apt learned toolchain — done):** `server-go/modules/sandbox/` (`sandbox.go`, `sandbox-learned.json`, bus stages `10753`/`10754`) observes `apt`/`apt-get install` commands, validates Debian package-name grammar, and returns sorted package sets to pre-bake into the next project image (`docs/modules/sandbox.md`).
- **Phase 5 partial (`off` and `proxy` modes — done):** `delegate_sandbox_package_access` supports `off` and `proxy` (`src/modules/workspace/workspace_turn.c:575`). In `proxy` mode, `aimee-delegate-egress` (`server-go/modules/sandbox/proxy.go`, `proxy_policy.go`, stages `10755`/`10756`) mediates package fetches over the UDS demux with an immutable registry allowlist (`DefaultPackageAllowlist`), DNS pinning, non-public IP blocking, and header stripping.
- **Phase 6 partial (`list` and `gc` CLI — done):** `aimee delegate sandbox list` (`delegate.sandbox_list`) and `aimee delegate sandbox gc` (`delegate.sandbox_gc`, `server-go/modules/delegates/imagegc.go`) are wired in `src/server/cli_dispatch_defs_data.h:142-143`.

## Remaining deliverables

Four concrete items from the original design remain unimplemented:

1. **`gated` and `governance` runtime package-access modes.** Extend `delegate_sandbox_package_access` in `server-go/modules/sandbox` (currently only `off` and `proxy`) with:
   - **`gated`:** Allowlist-enforced registry proxy where off-allowlist host requests pause for human approval via `execution-policy` (`require_approval`) / primary-session gate, adding approved hosts to a session- or project-scoped allowlist and auditing every verdict;
   - **`governance`:** Allowlist supplied strictly by `server-go/modules/governance` (organizational policy source); off-allowlist destinations fail closed with no interactive override.
2. **Multi-ecosystem learned pre-bake (beyond `apt`/`apt-get`).** Extend `server-go/modules/sandbox` learned-toolchain capture and `server-go/modules/delegates/sandboximage.go` to record and safely pre-bake proxied or failed runtime installs for `npm`, `pip`, and `cargo` (with strict per-ecosystem package-identifier grammar validation matching the existing Debian package-name boundary, and optional opt-out via `delegate.sandbox.learn_packages: false`).
3. **`aimee delegate sandbox build` CLI.** Expose an explicit `aimee delegate sandbox build [--workspace <path>] [--no-cache]` command alongside existing `list` and `gc` so operators can pre-warm or validate project sandbox images before a delegate turn runs.
4. **Automated LRU/age image GC policy.** Add a bounded retention policy (configurable max image count / age TTL) to `server-go/modules/delegates/imagegc.go` so stale `aimee-sbx:*` tags are pruned automatically without removing active or currently locked build images.

## Module Doctrine ownership

- **Go `sandbox`** (`server-go/modules/sandbox`) owns package-access policy modes (`off | proxy | gated | governance`), multi-ecosystem package-name validation, and learned-set persistence.
- **Go `delegates`** (`server-go/modules/delegates`) owns image-spec resolution, Dockerfile generation, build orchestration, and LRU/age GC policy.
- **Go `execution-policy` / `governance`** own interactive approval verdicts (`gated`) and org-supplied registry allowlists (`governance`).
- **C adapters** (`src/modules/workspace/`, `src/server/delegate_egress_adapter.c`) remain mechanical transport/fd-handoff adapters; delegates never open external sockets directly.

## Acceptance criteria

- **`gated` mode:** Allowlisted registry fetches succeed and log; off-allowlist requests park for human approval, proceed only on verified approval, and deny closed on rejection or timeout.
- **`governance` mode:** Registry allowlist is loaded from Go `governance`; off-allowlist requests deny closed with zero interactive prompt; missing/unavailable governance policy fails closed.
- **Multi-ecosystem learning:** Validated `npm`, `pip`, and `cargo` package names are captured with strict grammar checks (rejecting shell metacharacters, flags, URLs, and paths) and pre-baked into the next derived image; `delegate.sandbox.learn_packages: false` disables capture without weakening proxy policy.
- **CLI & GC:** `aimee delegate sandbox build` builds and reports the content-hash tag; automated LRU/age GC prunes expired `aimee-sbx:*` images while preserving active/locked images.
