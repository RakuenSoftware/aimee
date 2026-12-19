# Proposal: Attestable enforcement — default-on WORM authority, capture completeness, and off-host anchoring

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Origin:** Governance arc Part 1 (commissioned 2026-07-13; refreshed 2026-12-11 for shipped WORM/witness controls and Go-module ownership).
- **Arc companions:** [`governance-policy-surface-and-posture.md`](governance-policy-surface-and-posture.md) (Part 2), [`governance-agent-identity-and-artifact-trust.md`](governance-agent-identity-and-artifact-trust.md) (Part 3).
- **Builds on:** [`auditable-worm-audit-store.md`](../done/auditable-worm-audit-store.md), [`governance-decision-records-and-action-audit.md`](../done/governance-decision-records-and-action-audit.md), [`tiered-llm-p7-external-worm-witness.plan.md`](../done/tiered-llm-p7-external-worm-witness.plan.md), [`complete-record-of-bus-traffic.md`](../done/complete-record-of-bus-traffic.md).
- **Surfaces through:** [`operator-audit-activity-residual.md`](operator-audit-activity-residual.md).
- **Charter roles:** Enforce / Constrain-Verify / Gate-Promote.

## Current codebase baseline (what already shipped)

Several pieces of the original 2026-07-13 plan are now shipping in the tree:

- **Canonical WORM chain and v2 attribution hashing:** `src/modules/audit/audit_worm.c` (server SQLite store at `$AIMEE_HOME/audit/worm-live.db`) and `src/modules/audit/audit_worm_chain.c` (shared canonical row hash and checkpoint MAC), plus KB PostgreSQL outbox + `aimee-kb-worm` worker (`docs/WORM_WORKER.md`), with v2 hashes binding timestamps and full actor attribution (`ACG-003`).
- **KB external WORM witness:** Ed25519 checkpoint anchoring and verification exist on the KB witness path (`src/modules/kb/c/kb_store_witness_checkpoint.c`, `tiered-llm-p7-witness-*`).
- **Durable bus ledger emitter:** The C event-bus host tap and durability sink write ledger-classified module events and rare overflow/gap/reap facts to the daemon WORM ledger (`docs/ARCHITECTURE.md`, `done/complete-record-of-bus-traffic.md`).
- **KB runtime default:** `src/modules/kb/support/runtime_config_primitives.c` sets `.audit_worm_enabled = 1` for KB store support.

## Remaining gaps

The last mile from "we log verdicts" to "we can attest every enforcement verdict" remains open:

1. **Server WORM is still default-off and best-effort (A1).** `docs/gen/configuration.md` and `docs/modules/audit.md` record `audit_worm_enabled` as default-off on Server, with rotating `audit.log` still authoritative and WORM dual-write best-effort.
2. **Enforcer capture completeness is unverified by CI (A2).** Not every live enforcement choke point (attention guard, gateway policy, memory interception, S2 native gate, vault writes/grants, trigger/forge operations) is guaranteed by a CI lint guard to emit a chained WORM row.
3. **Verdict rows do not bind effective `policy_rev` (A3).** While turn manifests carry a `policy_revision` field (`src/core/turn_integrity/include/aimee/core/turn_integrity.h`), governed-action WORM verdict rows do not bind a canonical `policy_rev` digest with matching `policy.snapshot` rows proving which effective posture/config was in force.
4. **Server out-of-process sealer and cross-service anchor are absent (A4).** Sealing (`VACUUM INTO` + `FS_IMMUTABLE_FL`) still runs in-process rather than in a separate privileged sealer sidecar (`CAP_LINUX_IMMUTABLE` isolated from the live writer), and Server WORM does not yet anchor checkpoints off-host (e.g., to KB or an external witness endpoint).
5. **No `aimee audit attest` bundle command (A5).** Operators cannot generate a single signed, offline-verifiable attestation bundle over a time window.

## Module Doctrine ownership

- **Core `audit`** (`src/modules/audit/`, `server-go/modules/audit/`) owns canonical WORM record formation, chain verification, sealing contracts, and `aimee audit attest` bundle assembly.
- **Go `execution-policy`** (`server-go/modules/execution-policy`, principal `17`) and **Go `governance`** (`server-go/modules/governance`) own `policy_rev` computation and `policy.snapshot` generation whenever effective policy/config loads or reloads.
- **C bus host & resource plane** (`src/core/event_bus/`, `src/server/`) transport ledger-classified verdicts onto the durability sink without bypassing Go policy decisions.
- **Core `vault`** (`src/modules/vault/`) holds Ed25519 attestation/anchor keys.

## Remaining deliverables

### A1: Server WORM default-on and authoritative rollout

- Flip Server `audit_worm_enabled` to default-on (dual-write in `observe`, authoritative in `standard`, fail-closed writer in `hardened`, coordinated with [`governance-policy-surface-and-posture.md`](governance-policy-surface-and-posture.md)).
- Ensure `aimee audit verify` exits non-zero with an explicit "chain disabled — nothing verified" status whenever WORM capture is disabled rather than passing on an empty store.
- Run the hot-path fsync/throughput benchmark gate before promoting WORM from dual-write to authoritative default.

### A2: Capture completeness and CI bypass guard

Ensure every enforcement boundary emits a bounded, content-free chained WORM row:

- attention guard / session-worktree isolation (`tool.guard`, buffered client-side via authenticated hook report path);
- gateway policy (`gateway.policy` — subagent strip, response policing, model pin);
- memory interception (`memory.intercept`);
- integrity ingress (`ingest.integrity` at every `integrity_ingress_decide` site);
- S2 native gate (`s2.native_gate`);
- Vault mutations and capability grants (`vault.write`, `vault.capability` — fingerprints only);
- trigger fires and live forge operations (`trigger.fire`, `forge.op`).

Add a CI lint check verifying that enumerated enforcement/mutation entry points route through the durable audit emitter and fail CI on synthetic bypasses.

### A3: Policy-versioned verdicts (`policy_rev` + `policy.snapshot`)

- Compute a canonical `policy_rev` digest over governance-relevant effective configuration (guardrail mode, enforcement stage, integrity mode, active posture profile, toolset policy) on startup and live config reload.
- Record each distinct revision once as a self-describing `policy.snapshot` WORM row and include `policy_rev` in the allowlisted detail of every governed-action verdict row.

### A4: Privileged sealer sidecar and off-host Server anchoring

- **Sealer sidecar:** Separate minimal process holding `CAP_LINUX_IMMUTABLE` with no write access to the live WORM tail and a narrow `seal <path>` interface; `aimee-server` never holds `CAP_LINUX_IMMUTABLE`.
- **Off-host Server anchor:** Reuse the Ed25519 checkpoint-anchor contract (`{seq, head_hash, key_id, mac}`) to push Server WORM checkpoints to an append-only witness endpoint (e.g., `aimee-kb` when deployed, or a configured external witness). Anchor outage reports `amber` (stale anchor), never silently `green`.

### A5: `aimee audit attest`

Add `aimee audit attest --since <ts> --until <ts> [--json]` producing an Ed25519-signed bundle containing:

- window bounds and chain verification status (`green | amber | red` + first offending `seq`);
- newest checkpoint and off-host anchor status (`present`, `fresh`, `signature_ok`);
- active `policy_revs` seen in the window;
- verdict counts grouped by actor role;
- `uncovered_enforcers` from the A2 inventory so gaps are explicit.

## Non-goals

- TEE / remote code-identity attestation.
- Preventing tampering by a host-root attacker (the guarantee is bounded-window *detection* via off-host anchoring).
- Attesting model prompt/output content (only bounded enforcement metadata enters WORM).

## Acceptance criteria

- **A1:** Server defaults to WORM enabled; `aimee audit verify` fails non-zero when WORM is disabled; benchmark gate documents commit latency under `synchronous=FULL`.
- **A2:** Triggering allow/deny at each enumerated enforcer emits exactly one chained WORM row; CI lint rejects a planted bypassing call site.
- **A3:** Live config reload rotates `policy_rev`; rows before/after carry their respective revision; `policy.snapshot` reconstructs the exact effective flag set.
- **A4:** Tampering (edit/delete/reorder/truncate/backup-rollback vs anchor) turns `verify` red with the offending `seq`; sealer sidecar sets `FS_IMMUTABLE_FL` while `aimee-server` lacks `CAP_LINUX_IMMUTABLE`.
- **A5:** `aimee audit attest` produces a bundle that verifies offline against the public key and explicitly lists any uncovered enforcer.
