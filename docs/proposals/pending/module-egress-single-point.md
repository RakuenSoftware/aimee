# Proposal: One egress module, so unlogged external communication becomes impossible

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Date:** 2026-08-10
- **Charter roles:** Enforce / Constrain-Verify
- **Thesis:** Outbound network communication initiated by Aimee services must converge on the single
  Go `egress` module over the event bus so that "all egress is authorized and audited" is a
  structural property of the runtime rather than a per-caller convention.

## 1. Delivered baseline (current codebase)

The `egress` module (`server-go/modules/egress`, documented in [`../../modules/egress.md`](../../modules/egress.md))
already enforces this boundary for all ordinary Go process modules:

- **Bus contract:** Principal `32` serves seven ledger-classified stages at event kinds `12289`–`12295`
  (authorization, bounded unary HTTP, and SSE stream open/lifecycle/frame operations).
- **Transport controls:** `server-go/modules/egress/{egress,http,sse,credential,vault_pipe}.go` bind
  caller principal, `purpose`, method, destination, DNS resolution (dialing only validated numeric
  addresses), redirect refusal, and response/stream bounds before dialing.
- **Credential custody:** Forge requests use short-lived (30s) X25519-encrypted envelopes bound to
  caller, host, operation, and repository; MCP and memory-backend secrets resolve through an
  executable-attested private Vault helper pipe (`vault_pipe.go`) after `egress` becomes
  non-dumpable (`server-go/cmd/aimee-module/main.go`). Verified in CI by
  `tests/e2e/egress-vault-e2e.py`.
- **Audit isolation:** `governance_tap` in `src/modules/audit/obs_bus.c` writes metadata-only WORM
  evidence for events `12289`–`12295` while suppressing raw credential-bearing bodies from bus
  capture.
- **Static & runtime enforcement for Go process modules:**
  - `scripts/check-module-egress.py` rejects direct network/socket primitives in Go modules outside
    declared resource owners (`egress`, `postgres`, `sandbox`).
  - `server-go/cmd/aimee-module/network_guard_linux.go` installs a Linux seccomp filter denying
    IPv4/IPv6 socket creation in all Go process modules other than `egress`, `postgres`, and
    `sandbox` while preserving Unix-domain bus transport.

## 2. Remaining gaps

The product-wide single-egress invariant is not yet closed because legacy C outbound paths and
deployment-level network isolation remain outside `egress`:

1. **C-owned outbound paths tracked in `src/modules/core-network-contracts.json`:**
   `scripts/check-core-network-contracts.py` currently ratchets ten contract groups across C code.
   Excluding inbound listeners (`internet-listeners`) and declared local/transport seams
   (`thin-client-loopback-model-proxy`), the remaining outbound surfaces still bypass `egress`:
   - `trusted-provider-http` (8 files, 13 calls: `src/provider_client.c`, `src/server/providers/anthropic_http.c`,
     `src/forge_app_token.c`, `src/cmd_agent*.c`, etc.) — including streaming LLM traffic;
   - `legacy-core-module-http` (5 files, 17 calls) and `gateway-http` (5 files, 9 calls) and
     `kb-http` (3 files, 6 calls);
   - `web-egress-policy` (3 files, 4 calls);
   - `credentialed-git-processes` (8 files, 12 calls) — notably **git over SSH** and credentialed
     git subprocesses, which remain outside `egress`.
2. **Streaming LLM provider traffic & head-of-line isolation:**
   `egress` supports SSE (`sse.go`), but production LLM streaming across all providers is not yet
   consolidated on `egress` with measured throughput, per-target concurrency isolation (so slow
   provider streams cannot head-of-line-block forge or MCP calls), and backpressure telemetry.
3. **Production container network-namespace enforcement:**
   Linux seccomp blocks IPv4/IPv6 sockets in `aimee-module` processes, but production container
   deployments do not yet run non-egress module processes in an isolated network namespace
   (`--network none` or equivalent) where kernel routing physically cannot reach external networks.

## 3. Target design (Module Doctrine alignment)

Under the Module Doctrine ([`../../ARCHITECTURE.md`](../../ARCHITECTURE.md)):

- **C owns** only the event bus, inbound mTLS/MCP/external listeners, HTTP `/v1`, and the audit tap.
- **`server-go/modules/egress` owns** all module-initiated outbound HTTP, SSE, and governed
  non-HTTP egress (including provider streaming and git remote transport), plus per-target
  concurrency/queue isolation.
- **`server-go/modules/postgres` and `server-go/modules/sandbox`** remain the only declared
  non-egress resource-owner transports (database and sandbox runtime).
- **Credentials stay out of callers:** once [`vault-bus-only-access.md`](vault-bus-only-access.md)
  and provider/git migrations land, provider and forge tokens resolve only inside `egress` via
  attested Vault custody, never inside C server handlers or caller modules.

## 4. Sequencing

1. **Converge remaining C outbound HTTP callers (`legacy-core-module-http`, `web-egress-policy`,
   `gateway-http`, `kb-http`, `trusted-provider-http`) onto `egress`** as their owning logic moves
   to Go modules (`providers`, `delegates`, `git`, `memory`), deleting each entry from
   `src/modules/core-network-contracts.json` in the same PR.
2. **Add per-target concurrency isolation and streaming benchmarks** in `server-go/modules/egress`
   to verify production LLM SSE token rates without buffering full responses or blocking forge/MCP
   traffic.
3. **Close non-HTTP git egress (`credentialed-git-processes`):** route git HTTPS/SSH remote
   operations through a governed `egress` transport (or attested egress-mediated proxy/relay) so
   git-over-SSH is enforced and audited rather than exempted.
4. **Enforce production network-namespace isolation** for non-egress, non-postgres, non-sandbox
   module processes in container images and deployment manifests.

## 5. Acceptance criteria

- `src/modules/core-network-contracts.json` contains zero outbound HTTP or `credentialed-git-processes`
  entries for server/KB runtime binaries (`scripts/check-core-network-contracts.py` passes with those
  capabilities removed).
- `scripts/check-module-egress.py` and `server-go/cmd/aimee-module/network_guard_linux_test.go`
  continue to fail closed on any direct network primitive or socket creation outside `egress`,
  `postgres`, and `sandbox`.
- Container E2E verification proves non-egress Go module processes cannot establish external
  TCP/UDP/DNS connections even if seccomp is bypassed (network-namespace isolation).
- Streaming LLM provider requests run end-to-end through `egress` (events `12291`–`12295`) at
  production token rates without whole-response buffering, and concurrent slow streams do not starve
  forge or MCP requests.
- Git-over-HTTPS and git-over-SSH remote operations are mediated and WORM-audited through `egress`
  with credentials confined to `egress` and Vault.
- Every outbound call produces a metadata-only WORM audit record via `governance_tap` with no code
  path capable of omitting it and no raw credentials or response bodies written to capture or WORM.
