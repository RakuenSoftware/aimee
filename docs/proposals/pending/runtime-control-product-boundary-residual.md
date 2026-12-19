# Runtime and Control product boundary: Go residual

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Archived source:** [`product-governance-web-and-config.md`](../done/product-governance-web-and-config.md)
- **Corrective history:** Restored 2026-08-16 by PR #2726 after rejection #2690 (`docs/proposals/REJECTION_AUDIT_2026-08-15.md`). Updated 2026-12-11 to reflect the extracted external `aimee-module-config` owner and the Module Doctrine target for web HTTP surfaces.

## Delivered baseline and current gaps

- The physical `runtime-web/` and `control-web/` executables are Go services, while their separately supervised Go modules under `server-go/modules/runtime-web/` (principal `23`, event `9985`) and `server-go/modules/control-web/` (principal `24`, event `10241`) own bounded status/authorization policy decisions (`docs/modules/runtime-web.md`, `docs/modules/control-web.md`).
- Configuration ownership has been extracted into the external pure-Go module `github.com/RakuenSoftware/aimee-module-config` (pinned in `server-go/go.mod`, principal `2`, event `4609`, consumed via `server-go/config/` and `src/config_client*.c`), replacing the retired `server-go/internal/config` path.
- Under the Module Doctrine (`docs/ARCHITECTURE.md`), `runtime-web` and `control-web` are modules and get no long-term exemption: their domain logic stays in `server-go/modules/{runtime-web,control-web}` speaking only the event bus, while HTTP listeners/ingress converge on the C transport boundary.

The existing binaries and packaging do not yet satisfy the product-boundary contract: static GUI field lists, environment-specific enablement (`AIMEE_WEBCHAT_ENABLED`, `AIMEE_CONTROL_WEB_ENABLED`, `AIMEE_RUNTIME_WEB_ENABLED`), idle compatibility containers that run without becoming ready, legacy product names (`aimee-server`, `aimee-kb`), and packaging that implies availability independently remain open gaps.

## Ownership

### Runtime and Control web modules and processes

- `server-go/modules/runtime-web` (with transitional HTTP host `runtime-web/`) owns Runtime browser presentation, authentication/session policy, dashboard co-lifecycle, and web readiness.
- `server-go/modules/control-web` (with transitional HTTP host `control-web/`) owns the equivalent Control Plane console surface and fail-closed console-admin/fleet route authorization.
- Neither dashboard has a separate module, descriptor, enable key, standalone listener, or lifecycle; each dashboard is inseparable from its owning web module.
- Each web surface publishes one startup state (`disabled`, `starting`, `ready`, `degraded`, or `failed`) bound to its product, effective-config version, asset version, and upstream transport state. Process existence is not readiness.

### Effective settings and capability truth

- `github.com/RakuenSoftware/aimee-module-config` (`config`, principal `2`) is the authority for persisted/default settings, combined with admitted module/process state from `module-runtime` to produce one effective snapshot.
- CLI schema, API schema, both GUIs, and `GET /v1/capabilities` project that same effective result. Every projected field carries its owner, activation condition, reload class, secrecy class, and proven production consumer.
- Missing, invalid, stale, or mismatched input fails closed and never advertises a configured-but-inactive surface as effective.

## Lifecycle, disablement, and omission

`runtime.web.enabled` and `control.web.enabled` are startup-evaluated, restart-class controls owned by `config` and their owning web modules (no automatic live restart):

- **Disabled at cold start:** Supervision does not launch the web surface (and if invoked accidentally during migration, it must not register, bind, load/serve assets or routes, start jobs, emit active metrics, or report ready). An idle container is not an active web process and cannot satisfy readiness.
- **Omitted from a build/profile:** The selected binary/module, SPA assets, service/image layer, module grant/registration, routes, metrics, and linked symbols are absent. Core never renders or proxies a fallback HTML dashboard.
- **Headless parity & fault isolation:** Runtime and Control remain fully operable via headless CLI, config, MCP/ACP, and non-web `/v1` APIs when either GUI is disabled or omitted; failing, restarting, disabling, or omitting one web surface never affects the other product or unrelated core capabilities.
- **Route indistinguishability:** Legacy web route aliases disappear with their owning module; externally, disabled and unknown routes share the same bounded response shape while internal audit retains `capability_absent`.

## Product and transport boundary

- Aimee Runtime (`server` composition, principal `34`) remains the per-user interaction boundary and Aimee Control (`kb` composition, principal `35`) remains the multi-tenant governance/shared-knowledge boundary. Each hosts its own local event bus; admission on one bus never exposes a module on the other.
- Cross-product calls use the authenticated, versioned `/v1` HTTP/TLS transport preserving product, principal/tenant, request, protocol-version, deadline, and correlation identity. No in-process call or bus shortcut may bypass network auth or merge readiness domains.

## Naming, packaging, and upgrades

- Canonical product identity is `aimee-runtime` and `aimee-control`; `aimee-server`, `aimee-kb`, `AIMEE_WEBCHAT_*`, and `CONTROL_WEB_*` remain bounded compatibility aliases with documented owner, mapping, supported window, and removal gate.
- Docker, Compose, systemd, and install scripts consume canonical identity, capability, and readiness mechanically without inventing a second enablement policy or inferring readiness from a PID/container.
- Upgrade and rollback evidence covers legacy-name -> dual-name transition -> canonical-only releases, with mixed-version interoperability or explicit actionable version refusal.

## Acceptance criteria

- Runtime-only, Control-only, and full deployment fixtures report exact product identity, route, effective config, capability, process, and readiness state from the Go module owners (`config`, `runtime-web`, `control-web`).
- Cold-start disablement of either web surface leaves zero listener, registration, route, asset, job, active metric, or ready claim while all headless journeys pass.
- Build-profile omission proves absence of executable/module, assets, image/service layer, grant, registration, routes, metrics, and linked symbols, with no core HTML fallback.
- Killing, failing, restarting, disabling, or omitting one web surface leaves the other product and unrelated core capabilities healthy and truthfully reported.
- CLI schema, API schema, both GUIs, and capability advertisements are exact projections of one effective config/process snapshot; tests reject static-only, unowned, unread, secret, stale, wrong-activation, and configured-but-inactive fields.
- Updating a restart-class web setting persists a new validated config version without claiming live effect; the next cold start applies it before binding or fails closed without reverting to the old advertised state.
- Cross-product integration tests prove authenticated `/v1` traffic with zero cross-product bus paths and distinct typed outcomes for auth, deadline, version-mismatch, and remote-unavailability failures.
- Package/install tests prove canonical names, bounded compatibility aliases, and compatible upgrade/rollback in both mixed-version directions.
