# Browser workspace

The browser is a client of `aimee-server`, `aimee-wfe`, and `aimee-kb`. It owns login and UI session
state; it does not own product data.

Login is a **local PAM account** in the `aimee-webchat` group, checked through the `aimee` PAM
service, the same stack the KB's `/v1/identity/login/pam` uses. Accounts outside that group are
never dashboard logins, so the container's own system users cannot sign in. An unavailable PAM stack
is reported as such rather than as a wrong password.

Which account-management flow applies follows the connected KB's `/v1/identity/auth-mode`. Under
`oidc` the identity provider owns accounts, local account management is refused, and the wizard's
account step disappears. Dashboard login itself remains PAM in this release. Do not configure an
OIDC-only identity deployment until browser OIDC login is available. Any failure to reach the KB
resolves to PAM, which is the mode with a local answer.

## Pages

- **Chat:** server-owned conversations and tools.
- **Dashboard:** server-incurred agent, token, cost, latency, cache, guardrail, and readiness metrics.
- **Projects:** git accounts, clones, workspaces, and per-page project selection.
- **Agents / Roundtables:** roster, probes, role coverage, presets, and seats.
- **Edit Workflows:** build typed graphs, data bindings, loops, child workflows, and delegate blocks.
- **Workflow Actions:** submit proposals, inspect durable runs, resolve human gates, and configure triggers.
- **Graph:** code and relationship exploration.
- **Logs:** action/audit views for the selected service.
- **Settings:** allowlisted typed configuration.
- **Editor:** per-user VS Code through the authenticated proxy.

Each page keeps its own project selection. Selecting a project does not grant authority; every server
route checks the current principal and scope.

## Dashboard metrics

Panels are based on work the server incurred: delegations, role/agent success, tokens, cost,
latency, cache efficiency, provider mix, tool activity, guardrail actions, sessions, and readiness.
Users can hide and reorder panels; layout is browser preference, not server state.

The Logs page is separate because audit rows and operational logs have different retention and
access rules. The KB has its own internal administration surface.

Database readiness uses the server's cached database probe; an empty memory
store is healthy. An instance with no delegation history shows `idle`, with an
explanation, rather than a warning. The Memory panel counts local personal
memories. Repository source belongs to the code index and is not counted as
personal facts. When the memory module is offline, requests degrade cleanly and
the dashboard surfaces a memory-offline alert banner. A real database failure or
stale readiness sample still makes the readiness report fail.

## Settings

The Settings page edits the same field descriptors as `aimee config`, including
per-model `reasoning_effort`. It cannot expose secrets or a raw YAML editor. See
[Settings](SETTINGS.md).

## Embedded mode

When `aimee-runtime-web` runs with `AIMEE_DEPLOYMENT_PROFILE=embedded`, the UI
omits appliance-management chrome, mounts its SPA and redirects under
`AIMEE_WEB_BASE_PATH`, and serves behind a local reverse proxy (`AIMEE_WEB_NO_TLS=1`
is accepted only on loopback bind addresses). See
[Embedded Linux runtime](DEPLOYMENT.md#embedded-linux-runtime).

## Managed deploy

The setup wizard can start the KB container when the server has the Docker socket. That
is Docker-host authority. Use the split stack when the browser must not control deployment.

## Security

Browser requests need login, secure cookies, CSRF checks for mutation, and principal propagation.
The proxy uses deny-by-default route families. Provider and Git credentials stay in the server vault;
dashboard passwords belong to local PAM, with a root-only verifier persisted for container recovery.

See [Web git security](WEBCHAT_GIT_SECURITY.md), [Workflow Actions](WORKFLOW_ACTIONS.md), and
[VS Code](VSCODE.md).
