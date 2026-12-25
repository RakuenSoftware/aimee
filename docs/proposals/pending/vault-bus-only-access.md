# Vault: reachable only by core, over the event bus

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Date:** 2026-08-07 (operator ruling)
- **Charter roles:** Enforce / Constrain-Verify

## 1. The invariant

Nothing in a running Aimee daemon may reach the credential vault except **core**, and core reaches
it **over the event bus**.

A thin client, delegate, or any Go/C module that needs a credential operation sends a typed request
to core over the bus; core owns the bus and enforces routing, authorization, and audit. Relay hops
through core are permitted; direct library linkage or direct store access from runtime components
is forbidden.

## 2. Current codebase reality

Despite 26 Go process modules now running under `server-go/modules/` (listed in `GO_PROCESSES` in
`scripts/validate_module_process_contracts.py`, including `execution-policy` at principal `17`,
`postgres` at principal `28`, `aimee` at principal `30`, `egress` at principal `32`, `providers` at
principal `33`, `server` at principal `34`, and `kb` at principal `35`), **`vault` has no Go process
module (`server-go/modules/vault/` does not exist)** and remains declared `execution: core` in
`src/modules/process-contracts.json` and `CORE` in `scripts/validate_module_process_contracts.py`.

Because `vault` is still compiled as an in-process C library (`src/modules/vault/`, documented in
[`vault.md`](../../modules/vault.md)), callers link and invoke it directly without crossing the
event bus:

- **Non-core module C files calling `vault_service_*` / `vault_store_*` directly:**
  - `src/modules/git/git_forge_vault.c`
  - `src/modules/git/git_host_cred.c`
  - `src/modules/git/git_oauth_github.c`
  - `src/modules/git/git_oauth_device.c`
  - `src/modules/delegates/delegate_credential_retry.c`
  - `src/modules/kb/c/vault_pg.c`
- **Server and KB daemon files calling `vault_service_*` / `vault_store_*` directly:**
  - Server: `src/server/vault/server_vault.c`, `src/server/vault/server_vault_bootstrap.c`,
    `src/cli_runners/gemini_headless.c`, `src/server/ingress_preinject.c`, `src/server/auth/oauth_tokens.c`,
    `src/kb/auth/pki.c`, `src/server/server_agent.c`, `src/cli_runners/server_cli_oauth.c`,
    `src/server/server_http_routes.c`, `src/server/http/server_http_routes_git.c`,
    `src/server/vault/vault_audit_bridge.c`
  - KB: `src/kb/kb_main.c`, `src/kb/enroll.c`, `src/kb/http/kb_http_identity_login.c`,
    `src/kb/vault/kb_vault_rotation_worker.c`
- **Offline exception (intentional):** `src/kb/management/kb_mgmt_status_provision_main.c` is an offline,
  owner-only bootstrap tool deliberately absent from `all`, install targets, runtime images, and
  ordinary `aimee-kb` linkage (enforced by `test_build_integrity.sh`). It runs with no daemon and
  therefore no bus; it keeps direct store access, and the runtime invariant is unaffected.

Meanwhile, `server-go/modules/egress/vault_pipe.go` already demonstrates process-isolated credential
resolution via an executable-attested private helper pipe (`tests/e2e/egress-vault-e2e.py`), but
general runtime vault operations still bypass the bus.

## 3. Architecture decisions (aligned with Module Doctrine)

### 3.1 KB credential provisioning: one `vault` process module per daemon bus

Server and KB do not share a bus or a vault store:

- `obs_bus_configure_daemon_module_runtime` derives independent bus endpoints per daemon
  (`<config>/<daemon>-module-bus.sock` and `<config>/modules.d/<daemon>`): `server_main.c` passes
  `"server"` and `kb_main.c` passes `"kb"`. A module attached to one bus is unaddressable from the
  other.
- Per P10 ([`tiered-llm-p10-shared-vault-core.md`](../done/tiered-llm-p10-shared-vault-core.md)),
  the two deployments use distinct custody and storage profiles: Server uses local encrypted file
  storage with single-user custody; KB uses PostgreSQL-backed storage (served through
  `server-go/modules/postgres`), multi-tenant isolation, external-anchor custody
  (KMS/TPM2/PKCS#11), seal barriers, and WORM auditing.
- Therefore, **each daemon supervises its own `vault` process module on its own bus**, instantiated
  with that daemon's P10 profile. Neither daemon accesses the other's vault.

### 3.2 Why `vault` leaves `CORE` without circularity

The archived capability contract ([`aimee-core-capability-contract.md`](../done/aimee-core-capability-contract.md))
originally grouped `vault`, `execution-policy`, and `audit` into the C trust kernel so the bus would
not depend on a module it was routing to. That argument does not hold for `vault`:

- `execution-policy` has **already** moved out of `CORE` into a required Go process module
  (principal `17`, event `8449`; see [`complete-record-of-bus-traffic.md`](../done/complete-record-of-bus-traffic.md)).
- Nothing in the ouroboros ring references the vault (not runtime, admission, or routing): attach
  admission compares peer UID and resolved executable path against `.grant` manifests from the
  kernel, requiring zero vault credentials.
- Moving `vault` out of `CORE` in `scripts/validate_module_process_contracts.py` and
  `src/modules/process-contracts.json` (leaving `audit` in the C core tap) introduces no bus
  circularity. Because the validator refuses a core component carrying process fields, removing
  `vault` from `CORE` and adding its process contract fields must land together.

### 3.3 Storage and egress integration

- **PostgreSQL access:** The KB profile of the `vault` module must reach PostgreSQL through
  `server-go/db` and `server-go/modules/postgres` over the KB bus (no direct `libpq` linkage).
- **Secret exposure discipline:** Bus frames carrying vault operations must be marked sensitive in
  `governance_tap` (`src/modules/audit/obs_bus.c`) so raw secrets never enter diagnostic capture or
  WORM while metadata (caller principal, credential reference, operation, verdict, outcome) is
  durably recorded in WORM.
- **Egress handoff:** `egress` (`server-go/modules/egress`) continues to obtain scoped credentials
  without exposing raw secrets to ordinary caller modules; its helper contract converges onto the
  core-mediated vault boundary rather than direct filesystem/store reads.

## 4. Deliverables

1. **Contract & principal allocation:** Remove `vault` from `CORE` in
   `scripts/validate_module_process_contracts.py`, declare `vault` as a required Go process module
   (`execution: process`, `runtime: go`, `placements: ["server", "kb"]`) in
   `src/modules/process-contracts.json` with a dedicated principal ref and ledger-classified stage
   event kinds, and add `server-go/modules/vault` (one instance per daemon bus, instantiated with
   that daemon's P10 profile and preserving hardware custody contracts for KMS/TPM2/PKCS#11).
2. **Core-only bus routing:** Enforce in bus grant generation and routing that **only the core host
   principal** may send requests to `vault`'s event kinds; any other module attempting to address
   `vault` directly is refused at the bus.
3. **Convert Server and KB core call sites:** Replace direct `vault_service_*` / `vault_store_*`
   calls in `src/server/` and `src/kb/` with typed bus requests. `/v1/vault/*` remains the HTTP
   surface owned by C core.
4. **Sever direct linkage from runtime binaries and modules:** Remove `vault_service_*` and
   `vault_store_*` calls from `src/modules/git/`, `src/modules/delegates/`, and
   `src/modules/kb/c/vault_pg.c`, and remove vault library linkage from `aimee-server`, `aimee-kb`,
   and all non-vault module binaries. Keep `kb_mgmt_status_provision_main.c` excluded on the offline
   boundary already drawn by `test_build_integrity.sh`.
5. **Audit & capture hardening:** Mark all `vault` event kinds `durability: ledger` in
   `src/modules/process-contracts.json` (checked by `scripts/check_event_durability.py`) and
   suppress raw secret payloads from bus capture in `src/modules/audit/obs_bus.c`.

## 5. Sequencing

Extract `server-go/modules/vault` & contract -> convert core call sites -> enforce core-only bus
routing -> sever direct C linkage from runtime binaries. Reversing the last two steps leaves a
window where callers are cut off before the replacement path carries them.

## 6. Completion evidence

- `vault` is a required Go process module in `src/modules/process-contracts.json` (absent from
  `CORE` in `scripts/validate_module_process_contracts.py`) with one instance per daemon bus
  (Server and KB profiles).
- A build/link gate fails if any non-core component that ships in a runtime image links
  `vault_service_*` or `vault_store_*` symbols (explicitly excluding offline
  `kb_mgmt_status_provision_main.c`).
- A bus-routing fixture fails if any non-core principal addresses a `vault` event kind directly.
- End-to-end tests prove git forge auth, delegate credential retry, agent key resolution,
  `/v1/vault/*`, and KB vault unlock/rotation/seal paths all succeed exclusively over the bus, with
  metadata-only WORM audit entries and zero plaintext in bus capture.

## 7. Not in scope

Authorization of the `/v1/vault/*` routes themselves. That is a separate, already-actioned concern
(`vault.list` was previously gated only by `CAP_DELEGATE`, which `CAPS_AUTHENTICATED` includes, so
any unrevoked client cert could enumerate server credential names) fixed independently of where the
vault runs.
