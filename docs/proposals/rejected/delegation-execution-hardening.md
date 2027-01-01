# Proposal: separately review delegation execution and authority

- **State:** rejected
- **Updated for current system:** 2026-12-11
- **Origin:** Execution features introduced during the IR migration, removed at the repository owner's request on 2026-10-27 (see [`IR_MIGRATION_HANDOFF.md`](../../IR_MIGRATION_HANDOFF.md)); not part of the IR/browser migration or approved for rollout.
- **Preserved code:** Commit `9d257322da116facd5c9590d531dbd781d633916` (local ref `archive/ir-before-scope-strip-9d257322`, branch `proposal/deferred-execution-and-accounting`).

## Problem and possible value

Canonical model messages do not by themselves define permission to start a subprocess, use a
workspace, obtain credentials, or recover a container after a crash. Those concerns require explicit
design and scope review rather than being introduced as incidental consequences of changing message
representation.

Three additions may merit independent work (each scoped and reviewed separately):

1. **Host-owned ACP execution and resource callbacks:** Incoming ACP/OpenCode support remains in
   `testing`, while the outgoing ACP client and host execution path were retired after deferring
   this feature. Enabling host-owned ACP execution is a capability expansion over rejecting
   unsupported native adapters.
2. **Durable delegation authority:** Binding a caller, workspace, credentials, and source to a child
   execution. The removed implementation used authenticated, encrypted descriptors and propagated
   execution scope through workflow APIs.
3. **Docker resource receipts, private helper access, durable leases, and restart cleanup:** Changes
   acquisition, mount, and crash-recovery lifecycle behavior beyond canonical IR.

## Ownership and review boundaries

- **Existing owners to reuse:** `server-go/modules/delegates/` (delegation dispatch),
  `server-go/modules/workspace/` (workspace scope), `server-go/modules/sandbox/` (container policy),
  `src/modules/vault/` (credential custody), and `server-go/modules/aimee/` (`aimee-identity`,
  `aimee-delegation`, `aimee-lifecycle`). Do not introduce a parallel authority system or a new
  persisted contract merely to carry information already available at dispatch.
- **Contract separation:** Keep model messages in canonical IR (`src/modules/ir/`) and leave
  control, authority, and workflow records as their own typed contracts.
- **Scope discipline:** Assess each of the three additions as a separate change with a concrete
  supported use case and the smallest implementation. Preserve existing behavior unless explicitly
  approved. Specify unsupported adapters, credential context, cancellation, crash recovery, and
  compatibility before modifying runtime behavior.

## Preserved implementation and acceptance

The existence of commit `9d257322da116facd5c9590d531dbd781d633916` on
`proposal/deferred-execution-and-accounting` is not evidence of approval or final qualification, and
earlier browser qualification does not qualify a future feature branch.

Acceptance for any future slice requires:
- Explicit owner approval of the capability expansion and schema/migration impact (avoiding
  unmerged authority migrations).
- Dedicated tests covering unsupported adapters, credential scoping, cancellation, and crash
  recovery without creating a parallel execution implementation solely for fixtures.
- Full verification against the IR boundary (`scripts/check_ir_bypass.py`) and existing module
  process contracts (`src/modules/process-contracts.json`).

## Rejection note (2027-01-01)

- **State:** rejected
- **Reason:** Explicitly removed at repository owner request and marked not approved for rollout without separate scope review.
