# Turn-scoped change sets and safe workspace restore

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Review history:** Roundtable-approved design candidate (revision 4), updated for the Go-module + PostgreSQL DB1 + `runtime-web` architecture.
- **Scope:** Deterministic execution safety for Aimee-managed worktrees.
- **Charter fit:** Strengthens existing **Execute / Persist / Enforce / Review** boundaries without adding a new policy engine, conversation store, workspace abstraction, or approval system.

## Executive decision

Extend the existing `fsnap` / `aimee rewind` feature into a server-owned, turn-scoped change-set service. The safe unit is one completed Aimee execution in one managed worktree — not a Git branch, an internal model/tool round, or a conversation branch.

The first release (P0–P5) is deliberately narrow:

- co-located `WS_PROVIDER_SHARED` workspaces and Aimee-managed session worktrees only;
- native `write_file` and `edit_file` mutations only (including file creation);
- regular-file and absent-file preimages only (no symlinks, directories, devices, FIFOs, ACLs, or xattrs);
- conflict-free exact-CAS restore only (no `--force` override);
- filesystem restore only (no conversation truncation or history rewriting);
- detected-sensitive content is refused, not encrypted;
- arbitrary shell, direct Git, external CLI harness, and undeclared write-capable MCP turns are `observe_only` and never advertised as safely restorable;
- restore applies the complete sealed set (partial/path-selected restore is deferred).

Git `HEAD` is not the turn baseline because uncommitted user edits (`HEAD = A`, user's pre-turn state = `B`, post-turn state = `C`) must restore to `B`, not `A`.

## Current codebase state and concrete gaps

The shipped legacy path spans:

- `src/server/agent/agent_tools.c` (`agent_tools_begin_turn`) resetting a thread-local snapshot ID per internal tool round;
- `src/modules/tools/agent_tools_dispatch.c:845,888` calling `auto_snapshot_record()` before edit/write paths;
- `src/modules/tools/agent_tools.c:690-713` calling `db1_fsnap_get_or_create` / `db1_fsnap_record_file` when `config_rewind_auto_snapshot()` is enabled;
- `server-go/modules/aimee/families/runtime_fsnap.go` (migrated from retired SQLite `src/db1/fsnap.c` to PostgreSQL via Go `postgres` on principal `30`);
- `src/cmd_rewind.c` (`aimee rewind`) and `runtime-web/` (replacing the old `webchat/` directory).

Seven concrete correctness and ownership gaps remain:

1. **Latest-wins overwrite bug:** Recording a second write to the same path inside one snapshot overwrites the first preimage instead of preserving the original pre-turn bytes.
2. **Silent capture failure:** Capture errors are ignored and the mutation proceeds without marking the set incomplete/invalid.
3. **Wrong granularity:** Snapshots group by internal model/tool round rather than the server-owned user turn (`presence_turn_id`), splitting one user turn into multiple checkpoints and breaking first-preimage semantics across rounds.
4. **Wrong filesystem on non-shared providers:** Capture reads host paths directly even when mutations execute through detached or container workspace providers.
5. **Unsafe restore path:** Restore relies on stored absolute paths without session/owner checks, `O_NOFOLLOW`/`openat2` resolution, current-state CAS, per-worktree fencing leases, or a durable compensating journal.
6. **Direct-store CLI assumptions & misleading `--no-restore`:** `cmd_rewind.c` must be a thin `/v1` client against server-owned state, and `--no-restore` must not claim to truncate canonical conversation history.
7. **Inline DB blobs:** Preimage bytes belong in a per-principal content-addressed blob store (`$AIMEE_HOME/rewind/blobs`) rather than unbounded inline DB rows.

## Ownership and Module Doctrine boundaries

Under the Module Doctrine ([`docs/ARCHITECTURE.md`](../../ARCHITECTURE.md)), all rewind domain policy, state transitions, persistence, and authorization live in Go modules; C retains only mechanical `/v1` HTTP ingress, thin-client CLI adapters, and fd-relative workspace I/O primitives:

| Concern | Current owner | Integration decision |
| --- | --- | --- |
| Change-set state machine, PostgreSQL schema, leases, & journals | Go `aimee` (`server-go/modules/aimee/`, principal `30`) via Go `postgres` (`docs/modules/postgres.md`) | Owns additive PostgreSQL tables (`rewind_change_sets`, `rewind_preimages`, `rewind_blob_refs`, `rewind_postimages`, `rewind_operations`, `rewind_restore_runs`, `rewind_restore_steps`, `rewind_worktree_leases`, `rewind_incidents`, `rewind_blobs`), CAS state transitions, and blob retention/GC policy. |
| User-turn identity & presence | `turn_registry.c`, presence turn ID ([`server-owned-turn-lifecycle.md`](../done/server-owned-turn-lifecycle.md)) | One primary change set keyed by `(session_id, presence_turn_id, managed_worktree_ref)`; internal tool rounds become append-only evidence only. |
| Path safety & worktree resolution | `workspace` (`src/modules/workspace/`, `docs/modules/workspace.md`) | Single root-fd `openat2` (`RESOLVE_BENEATH \| RESOLVE_NO_MAGICLINKS \| RESOLVE_NO_SYMLINKS`) no-follow resolver used for capture, seal, preview, preflight, apply, and compensation; refuses non-`WS_PROVIDER_SHARED` providers in P0–P5. |
| Native edit/write capture seam | `tools` (`src/modules/tools/agent_tools_dispatch.c`, [`proposal-hashline-edit-and-lean-websearch.md`](../done/proposal-hashline-edit-and-lean-websearch.md)) | Internal `mutation_prepare` / `mutation_finish` wrapper below existing mutation guards and above provider write; reuses anchored edit's already-read bytes and `diff.c` for previews. |
| Capability & action authorization | Go `execution-policy` (`server-go/modules/execution-policy/`, [`capability-scoped-agent-execution.md`](capability-scoped-agent-execution.md)) | Authorizes list/show/preview (`CAP_SESSION_READ`), restore (`CAP_TOOL_EXECUTE`), and repair/quarantine/incident ack (`CAP_SESSION_ADMIN`), plus exact session-principal ownership. |
| Audit & WORM evidence | Event bus → `audit` ([`auditable-worm-audit-store.md`](../done/auditable-worm-audit-store.md), [`governance-attestable-enforcement.md`](governance-attestable-enforcement.md), [`operator-audit-activity-residual.md`](operator-audit-activity-residual.md)) | Bounded content-free events (hashes/counts/enums only — never raw paths, diffs, or secrets) with stable event IDs for at-least-once `RESTORED_AUDIT_PENDING` retry. |
| Configuration | Go `config` (`docs/modules/config.md`, [`config-field-descriptor-save-residual.md`](config-field-descriptor-save-residual.md)) | Nested `rewind` config (`mode: off \| observe \| protected`, default `off`; byte/set caps). Legacy `auto_snapshot: true` maps to deprecated `legacy-observe` with a warning, never silently enabling blocking `protected` mode. |
| Surfaces | C `/v1` routes ([`route-descriptor-single-source-of-truth-residual.md`](route-descriptor-single-source-of-truth-residual.md)), thin `src/cmd_rewind.c`, MCP adapters, `runtime-web/` + `frontend/src/` | One Go domain service behind `/v1`, CLI, MCP (read-only preview; governed restore; no raw blobs), and `runtime-web` per-turn "Changes" UI (distinct from conversation branching). |

## Core design contracts

### State machine and first-preimage invariant

- **Change-set states:** `OPEN → ABORTED | INVALID | SEALED` (or via crash: `RECOVERABLE_OPEN → SEALED_INCOMPLETE`); `SEALED → EXPIRED | (RESTORE_IN_PROGRESS → RESTORED_AUDIT_PENDING → RESTORED | RESTORE_INCIDENT)`.
- **Insert-only first preimage:** Unique key `(change_set_id, canonical_relative_path)`. First successful capture wins (`A → B → C` restores `A`; `A → B → A` seals as no-op). Operation evidence is append-only and capped at 64 records per path; overflow marks the set `INVALID`.
- **Token-pair sealing:** `mutation_prepare` increments durable prepared-token count; `mutation_finish` increments terminal-token count. Normal seal runs before `turn_done` and requires equality; cancellation with verified completed writes seals `SEALED_INCOMPLETE`.
- **Sensitive content (`refuse` only in P0–P5):** Detected or unclassifiable secrets block protected capture (and thus block the mutation) so plaintext secrets never enter the blob store, preview, logs, or audit.

### Preview binding and journaled compensating restore

- **Short-lived preview ID:** Bound to `(requester_principal, set_id, manifest_hash, current_state_root_hash, expiry)`. Apply recomputes every field and fails with `preview_stale` or `cas_conflict` before the first write if anything drifted.
- **Journaled compensating restore (not "atomic"):** Acquires a DB1-backed per-worktree fencing lease (`rewind_worktree_leases`), captures current state as a terminal non-restorable compensation set, writes `rewind_restore_runs`/`rewind_restore_steps` (`STAGED`), stages same-filesystem fd-relative temps with `fsync`, commits via `renameat`/`unlinkat` rechecking the fencing token before each write, transitions to `RESTORED_AUDIT_PENDING`, emits the stable audit event, and finalizes `RESTORED`. Apply failure runs reverse-order compensation; non-converging compensation transitions to `RESTORE_INCIDENT` and freezes new mutations on that worktree until operator repair and acknowledgement.
- **Legacy containment (P0):** Disable `db1_fsnap_restore()` at all user-facing surfaces (returning `legacy_restore_removed`), keep legacy rows read-only/exportable as `legacy_unverified`, and remove the misleading `--no-restore` conversation label.

### Closed error taxonomy

Shared across Go `aimee`, `/v1`, CLI, MCP, `runtime-web`, and `aimee doctor`:
`owner_mismatch`, `unsupported_provider`, `unsupported_object`, `capture_failed`, `sensitive_refused`, `store_budget_exhausted`, `coverage_observe_only`, `root_identity_changed`, `path_resolution_denied`, `preview_stale`, `cas_conflict`, `restore_busy`, `compensation_failed`, `legacy_restore_removed`, `integrity_invalid`.

## Phased delivery

- **P0 — Contain legacy path:** Fix first-wins capture in `runtime_fsnap.go`, propagate capture errors, refuse non-shared providers, disable legacy restore (`legacy_restore_removed`), enforce session ownership on legacy list/export, keep v2 default-off.
- **P1 — V2 PostgreSQL storage, blob store, and turn binding:** Additive PostgreSQL migrations in `server-go/modules/aimee/families/`, `$AIMEE_HOME/rewind/blobs` with `0700`/`0600` atomic writes, sensitivity refusal, `presence_turn_id` binding, and `rewind` config.
- **P2 — Native mutation wrapper, no-follow resolver, and read-only preview:** Wire `mutation_prepare`/`mutation_finish` into anchored edit, legacy edit, and `write_file`; mark shell/Git/external-harness/undeclared-MCP turns `observe_only`; ship list/show/preview.
- **P3 — Journaled compensating restore:** Preview binding, exact CAS, fencing leases, compensation sets, crash-resumable journal, `RESTORE_INCIDENT` write-freeze, zero force paths.
- **P4 — Surface & audit parity:** `/v1` routes, thin `cmd_rewind.c`, governed MCP tools, `runtime-web` "Changes" UI + `turn_changes` presence notification, and WORM audit parity.
- **P5 — Doctor & measured rollout:** `aimee doctor` + `aimee rewind doctor --json [--repair|--quarantine|--ack-incident]`, async blob GC, metrics in `server-go/modules/observability/`, and canary rollout artifact.

## Acceptance criteria

1. **First-preimage & lifecycle correctness:** Across multiple internal tool rounds in one presence turn, `A → B → C` restores `A`, `A → B → A` seals no restore action, failed post-capture write followed by valid write still restores `A`, 65th operation on one path marks `INVALID`, and cancellation with completed writes seals `SEALED_INCOMPLETE`.
2. **Security & tenancy:** Cross-principal set/preview ID guessing fails closed (`owner_mismatch`); detached/container/mirror providers and shell/external-harness turns cannot produce restorable sets in P0–P5; adversarial path/root tests (parent swap, leaf symlink swap, `..`, moved/recreated root, cross-mount rename) fail before any target write; versioned secret fixtures prove detected/unclassifiable secrets never enter PostgreSQL, blobs, previews, logs, or audit; no force flag exists on any surface.
3. **Restore durability & fencing:** Crash injection across every blob, manifest, seal, journal, temp-write, rename, fsync, PostgreSQL commit, compensation, and `RESTORED_AUDIT_PENDING` boundary produces deterministic `doctor` recovery with zero false-green outcomes; stale fencing tokens cannot write after daemon replacement; compensation failure freezes the worktree until acknowledged.
4. **Parity & legacy containment:** CLI JSON, MCP, `/v1`, `runtime-web`, and `doctor` share identical enums; `turn_changes` fires before `turn_done` while reconnect queries PostgreSQL; every legacy restore path returns `legacy_restore_removed` without writing.
5. **Performance & rollout:** Protected capture adds <5% median and <15% p95 latency on eligible native writes; observe mode classifies ≥99% of native edit/write calls while reporting shell/external/unsupported turns separately.
