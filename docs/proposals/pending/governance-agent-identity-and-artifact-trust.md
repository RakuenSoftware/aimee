# Proposal: Per-agent identity, delegation chains, fleet registry, and Go-owned artifact trust policy

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Origin:** Governance arc Part 3 (commissioned 2026-07-13; refreshed 2026-12-11 for shipped controls and Go-module ownership).
- **Arc companions:** [`governance-attestable-enforcement.md`](governance-attestable-enforcement.md) (Part 1), [`governance-policy-surface-and-posture.md`](governance-policy-surface-and-posture.md) (Part 2).
- **Builds on:** [`mtls-client-identity.md`](../done/mtls-client-identity.md), [`tiered-llm-p8-thinclient-mtls.md`](../done/tiered-llm-p8-thinclient-mtls.md), [`cred-vault-consolidation.md`](../done/cred-vault-consolidation.md), [`auditable-worm-audit-store.md`](../done/auditable-worm-audit-store.md).
- **Charter roles:** Enforce / Classify-Score / Gate-Promote.

## Current codebase baseline (what already shipped)

Two parts of the original 2026-07-13 specification have already landed in the codebase and must not be rebuilt:

1. **Authenticated hook channel (original C5 — shipped).** `src/hook_session_token.c`, `src/headers/hook_session_token.h`, `src/cli/cli_session_start.c`, `src/cli/cli_main.c`, and `src/server/server.c` mint, store, present, verify, and revoke session-scoped `hook_token` values bound to `(session_id, client, principal)`, covered by `src/tests/test_hook_session_token.c`.
2. **Core artifact integrity verification (partial original C4 — shipped).** `src/artifact_trust.c`, `src/headers/artifact_trust.h`, and `src/tests/test_artifact_trust.c` implement content-digest/approval verification wired into project skills (`src/modules/skills/skill.c`), MCP plugin manifests (`src/modules/protocols/mcp/mcp_client_registry.c`), roundtable presets (`src/modules/roundtable/roundtable_preset.c`), and custom workflow blocks (`src/modules/workflows/wfe_custom.c`).

## Remaining gaps

The agent-identity and organizational-trust layer above transport authentication remains incomplete:

1. **Coarse delegate/autonomous principals (C1).** Delegates and autonomous trigger/workflow runs still resolve Vault credentials and emit action audit rows under the shared server principal or coarse `primary|delegate` role rather than distinct per-agent principals.
2. **No server-assembled delegation chain (C2).** Audit rows cannot prove *who* ultimately authorized a sub-delegate's action across hops (`operator -> session -> delegate -> sub-delegate`).
3. **No unified fleet registry (C3).** There is no single queryable inventory of armed workflows/triggers, registered delegates, hooked clients, and configured MCP/ingress clients, nor a check flagging gateway traffic from unhooked harnesses.
4. **Artifact trust policy and operator signing UX remain C-local and partial (C4 residual).** While `src/artifact_trust.c` verifies digests/approvals, there is no Go-owned trust-key policy in `server-go/modules/governance`, no `aimee artifact sign <path>` CLI verb for Ed25519 signing under `hardened` posture, and no unified WORM `artifact.load` / `artifact.approve` evidence across all executable artifact classes.

## Module Doctrine ownership

- **Go `governance`** (`server-go/modules/governance`) owns organizational trust-key policy, fleet registry queries/decision-record binding, and `hardened`-profile artifact signature requirements (optional module; core fail-closed enforcement remains intact when absent).
- **Go `delegates`** (`server-go/modules/delegates`) owns per-invocation delegate principal minting and delegation-chain propagation over the event bus.
- **Go `execution-policy`** (`server-go/modules/execution-policy`, principal `17`) evaluates per-agent principal and delegation-chain constraints at the action boundary.
- **Core `vault`** (`src/modules/vault/`) owns per-principal capability/grant enforcement (`delegate:<name>` prefix grants) and Ed25519 signing key custody.
- **Core `audit`** (`src/modules/audit/`) persists bounded, non-content WORM rows carrying `actor.principal_id` and `on_behalf_of`.

## Remaining deliverables

### C1: Per-agent principals

Mint a distinct principal at every delegate and autonomous launch:

- Delegates: `delegate:<name>:<job-id>` (sanitized per the existing CN charset).
- Autonomous trigger/workflow runs: `system:trigger:<rule>` or `system:workflow:<run-id>`.

Carry the minted principal in the server-side launch context (never agent-supplied) and use it for:

- **Vault credential resolution:** attach stable Vault grants to `delegate:<name>` (avoiding per-job Vault entry explosion) while recording the full `delegate:<name>:<job-id>` in audit rows.
- **Scope-bound callbacks:** issue `scope:<kind>:<id>:<secret>` session credentials rather than ambient server bearers.
- **WORM attribution:** populate `actor.principal_id` on every governed-action and lifecycle row.

### C2: Server-assembled delegation chains (`on_behalf_of`)

Extend the WORM audit actor metadata with a bounded, server-assembled `on_behalf_of` list (e.g., `uid:1000 -> session:S -> delegate:reviewer:J42 -> delegate:verifier:J43`), appended at dispatch by the server/`delegates` module and capped by existing delegation-depth limits within the WORM detail size budget. Agent-supplied actor claims are ignored.

### C3: Fleet registry (visibility against shadow agents)

Provide one queryable read model (surfaced via `/v1/audit/activity` or `/v1/governance/fleet` and `aimee` CLI, coordinated with [`operator-audit-activity-residual.md`](operator-audit-activity-residual.md)) covering:

- armed workflows and trigger rules (source, mode, workspace, owner decision record, last fire);
- registered delegates (toolset, container/local backend, Vault capability grants);
- hooked clients (heartbeat-registered from `session-start`, flagging gateway traffic without an active hooked session);
- configured MCP servers and ingress clients.

Require a linked decision record (`decision_log`) naming an accountable owner before arming an autonomous trigger rule, and emit WORM rows on registry mutations.

### C4 residual: Signed artifact trust policy and `aimee artifact sign`

Build on `src/artifact_trust.c` and Vault signing custody:

- Add `aimee artifact sign <path>` using a Vault-custodied Ed25519 key in the operator's trust set.
- Under `standard` posture, require verified hash pinning / operator approval (`artifact.approve` WORM row); under `hardened` posture, require valid Ed25519 signatures verified against the Go `governance` trust set, refusing unsigned artifacts closed.
- Emit `artifact.load` (allow/deny) WORM rows for skills, plugins, roundtable templates, and workflow definitions/blocks.

## Non-goals

- Replacing `src/hook_session_token.c` (already shipped).
- External SPIFFE/OIDC issuance for ephemeral delegate jobs (the `delegate:<name>:<job-id>` naming is chosen to map cleanly to SPIFFE later).
- Third-party marketplace distribution signing or behavioral reputation scoring.

## Acceptance criteria

- **C1:** Launching a delegate mints `delegate:<name>:<job-id>`; Vault denies credentials not granted to `delegate:<name>` and emits a WORM row naming the exact delegate principal; autonomous trigger runs emit `system:trigger:<rule>`.
- **C2:** A 4-hop `operator -> session -> delegate -> sub-delegate` chain produces an ordered 4-hop `on_behalf_of` in WORM; synthetic agent-supplied `on_behalf_of` fields are ignored/rejected.
- **C3:** Arming an autonomous trigger without an owner decision record is rejected; fleet registry lists all four actor classes; gateway traffic from an unhooked client is explicitly flagged.
- **C4 residual:** `aimee artifact sign` signs a skill/plugin/template/workflow; tampering invalidates verification; `hardened` posture refuses unsigned artifacts and records `artifact.load` allow/deny WORM rows.
