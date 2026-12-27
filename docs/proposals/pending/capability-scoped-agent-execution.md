# Proposal: Immutable Go capability scope for delegate disclosure and execution

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Date:** 2026-07-21; Go ownership rewrite 2026-08-16; refreshed 2026-12-11.
- **Charter roles:** Enforce / Constrain-Verify / Gate-Promote.
- **Decision review:** Aimee roundtable `roundtable-63c3bdcf141f50ede72fa2a7` approved the corrective intent and the unified-set, fail-closed unenforced-permission, and frozen provider mapping decisions with no findings.

## Correction and lifecycle

Old PR #2686 correctly observed that its prescribed `_Thread_local` state in `src/server/agent/agent_tools.c` and binding in `src/server/compute/server_compute.c` belonged to a superseded delegate execution path, but incorrectly rejected the safety objective along with that placement. The still-live resolve-once disclosure/dispatch parity invariant remains unimplemented in the current checkout and belongs to the Go `delegates` and `execution-policy` modules under the Module Doctrine.

## Problem and bounded objective

A delegate's advertised tools and executable tools can still be derived at different times from mutable role, toolset, registry, or adapter state. Re-resolution permits drift: a tool absent from the provider request can become executable later, a role/template change can widen a live run, an empty resolution can fall through to defaults, or a provider alias can resolve to a different canonical tool at dispatch.

The objective is narrow and load-bearing:

> For one delegate invocation, disclosure and dispatch consume the same immutable effective capability set. Every later authority may narrow it; nothing may widen it.

This proposal does not add a permission vocabulary, policy language, tool registry, persistence model, approval system, audit vocabulary, CLI family, or provider. It composes the Go seams that own delegate permissions and action authorization.

## Current codebase baseline and ownership

In the current checkout, `server-go/modules/delegates` already owns the building blocks from which the effective set is assembled, while `EffectiveCapabilitySet` itself is not yet implemented:

- `server-go/modules/delegates/permissions.go` resolves role permissions once, including exact scopes and enforcement points;
- `server-go/modules/delegates/permissions_stage.go` returns those grants, unenforced names, and `DeniedTools` in one bounded bus reply;
- `server-go/modules/delegates/toolpermissions.go` owns the permission-to-tool clamp and `AutoToolsForInvocation`;
- `server-go/modules/delegates/executor.go` owns Go delegate selection and subprocess lifetime;
- Note: `server-go/modules/delegates/capabilities.go` (`InferCapabilities`, event `6658`) is a model-modality routing heuristic (tools/vision/PDF/audio), not the invocation capability set specified here.

Under the Module Doctrine (`docs/ARCHITECTURE.md`):

- **Go `delegates`** (`server-go/modules/delegates`) owns `EffectiveCapabilitySet` construction and its invocation lifetime.
- **Go `execution-policy`** (`server-go/modules/execution-policy`, principal `17`, event `8449`) remains the sole final per-action authorization owner.
- **Workspace/mount, API, vault, egress, sandbox, governance, and approval enforcement** retain their own narrowing authority.
- **Provider adapters and retained C resource-plane handlers** translate names and transport the frozen set over the event bus; they never decide or re-resolve capabilities.

## One immutable `EffectiveCapabilitySet`

Go `delegates` resolves exactly one bounded set before provider request construction or execution. The set is the single resolved object for the invocation and contains:

- schema and resolver revision;
- invocation, authenticated principal, parent delegation, workspace, and correlation identities;
- canonical role, role-definition digest, explicit toolset selection, tool-catalog revision, and a digest of every resolution input;
- the ordered, duplicate-free canonical tool names;
- resolved permission grants, exact scopes, and enforcement points;
- denied-tool and unenforced-permission lists;
- provider kind plus the frozen provider-adapter revision and name mapping;
- issuance/lifetime bounds and a digest over the complete set.

The set is immutable and non-transferable. A consumer rejects a different principal, invocation, workspace, catalog revision, provider revision, correlation, input digest, or lifetime. The set is run-local evidence, not a reusable bearer token and not durable configuration.

Mount, API, disclosure, and dispatch receive projections of the same resolution instead of asking the role question again. This does not merge their enforcement points: workspace/mount still enforces repository write scope, APIs still enforce knowledge mutation, the tool surface still enforces tool/shell membership, and `execution-policy` still authorizes the proposed effect.

## Resolution rules

Resolution is one deterministic intersection, never a union of independent answers:

1. Bind authenticated invocation, principal, workspace, canonical role, and the exact optional role-definition bytes.
2. Resolve role permissions once. An absent definition may use the built-in role; a present empty definition is a deliberately powerless role. Unknown roles, unreadable or malformed definitions, duplicated grants, or unsupported scopes fail closed.
3. Refuse launch if any held permission has no enforcement point.
4. Apply the existing tools-on/off and turn conditions to the resolved `tools` permission.
5. Resolve the selected toolset once against an exact tool-catalog revision. An explicit override selects a toolset but cannot exceed the permission ceiling.
6. Remove every tool denied by the resolved permissions. Preserve the canonical tool ordering chosen by the resolver and freeze the result.
7. Freeze the provider mapping and complete set digest before constructing any provider request.

Any resolution error produces `bound_empty` plus a typed denial; it never falls back to a role, default toolset, environment channel, or prior pooled-worker state.

Explicit invocation states:

- `unbound`: named non-delegate compatibility callers only. A delegate invocation may not reach provider request construction or dispatch in this state.
- `bound_empty`: a valid or failed resolution with no executable tools. Disclosure emits none and dispatch denies every tool name.
- `bound_list`: the frozen ordered canonical list and its complete bound metadata.

Binding overwrites the complete prior state before resolution begins. Cleanup clears the complete state. Concurrent invocations cannot observe one another's set.

## Disclosure, provider mapping, and final authorization

Disclosure projects the ordered canonical names through the provider mapping frozen in the set. The mapping is versioned and injective for the exposed surface:

- a canonical tool unsupported by the provider may be omitted, which narrows the surface;
- two canonical tools may not map to the same provider name;
- an unknown, ambiguous, or dynamically introduced alias denies;
- reverse mapping at dispatch yields exactly one canonical member of the same set;
- a changed adapter revision requires a new invocation resolution rather than mutating the live set.

Filtering preserves the relative order of surviving provider definitions. Dispatch accepts only an exact canonical member recovered through the frozen provider mapping and the same `EffectiveCapabilitySet` used for disclosure.

Membership is a ceiling, not an action allow verdict. After exact membership succeeds, dispatch sends the typed action, arguments, principal, workspace, invocation, capability-set digest, and relevant permission scope over the event bus to Go `execution-policy` (principal `17`, event `8449`). Policy may deny or require approval based on the action and target. A policy denial remains a denial through all downstream adapters.

## Compatibility migration

Retained C delegate paths (`src/modules/delegates/`, `src/server/server_compute*.c`) consume a serialized projection of the Go-produced set over the event bus and act strictly as mechanical adapters:

- C may filter a provider array, perform exact membership checks against supplied canonical names, apply mount/API/tool denials already present in the set, and reject malformed, missing, stale, or mismatched set data;
- C may not re-resolve roles, definitions, permissions, toolsets, catalog membership, or aliases for a delegate invocation.

Provider subprocess flags such as `--allowedTools` are defense in depth, not the sole dispatch boundary. The authoritative Go membership check and final `execution-policy` verdict remain mandatory even when a provider offers its own restriction flag.

## Implementation slices

1. **Contract and resolver.** Define the bounded Go `EffectiveCapabilitySet` in `server-go/modules/delegates`, canonical bus encoding, complete input/set digests, explicit states (`unbound`/`bound_empty`/`bound_list`), overwrite/clear lifetime, and typed denial reasons.
2. **Permission composition.** Fold `permissions.go`, `permissions_stage.go`, and `toolpermissions.go` into the set; refuse unenforced grants; prove explicit definitions replace rather than augment built-ins.
3. **Catalog and provider mapping.** Bind an exact catalog and adapter revision, freeze the injective mapping, and prove omissions only narrow.
4. **Disclosure.** Make every Go-owned delegate provider construct its advertised tool surface from the set projection, preserving provider survivor order.
5. **Dispatch.** Require the same set digest and exact reverse-mapped canonical membership, then invoke Go `execution-policy` for the concrete action and target.
6. **Compatibility adapters.** Pass the serialized set over the bus to retained C/provider paths, remove their delegate role and toolset re-resolution, and retain them as negative-parity fixtures until native Go paths replace them.
7. **Promotion.** Inventory all delegate and non-delegate callers, run the paired parity and mutation suite, remove delegate `unbound` edges, and move this proposal to `done/`.

## Acceptance criteria

- **Resolver and lifetime:** Mutating a role definition, toolset, environment, permission table, or tool catalog after binding does not change the live invocation. Unknown role, unreadable/malformed definition, duplicate grant, invalid scope, missing catalog revision, resolution error, or unenforced permission refuses launch with a stable denial reason. `bound_empty` discloses zero tools and denies every dispatch without fallback. Cross-principal, cross-workspace, cross-invocation, cross-provider, stale-revision, expired, and digest-mismatched sets deny.
- **Paired disclosure and dispatch:** Interleaved disclosure and dispatch over one `bound_list` binding yield the identical canonical allowed set; every filtered name denies. Reversed/duplicate provider input arrays preserve survivor order without duplicate executable names. Unknown, ambiguous, duplicate, or post-bind aliases deny. An explicit toolset override containing a permission-denied tool cannot disclose or execute it.
- **Enforcement composition:** A capability-set member with disallowed arguments or target is denied by `server-go/modules/execution-policy`, and that denial holds through all adapters. Removing provider CLI flags in a negative fixture still produces authoritative dispatch denial.
- **Integration and parity:** CLI/API delegation, workflow (`aimee-wfe`), roundtable, gateway, and background delegate journeys bind a set before provider construction or deny; no delegate journey uses `unbound` fallback. Go and retained C adapters produce identical allow/deny results across frozen parity and mutation fixtures.
