# Dynamic tool egress: authenticated registration identity

- **State:** done (archived 2027-01-01; implemented `server-go/modules/tools/dynamic_egress_registry.go` + `dynamic_egress_registry_test.go`, C identity-bound `wfe_is_externalization_tool_with_identity` in `src/modules/workflows/wfe_externalization.{h,c}`, and `unit-test-tool-egress` coverage for forged prefixes, reconnects, collisions, rotation, and host-CLI parity.)

**Archived parent:** [`dynamic-tool-egress-classification.md`](../done/dynamic-tool-egress-classification.md)

## Remaining deliverables

- Bind every dynamically registered tool to an authenticated server/installation identity.
- Derive egress policy from that identity and declared capability, not a mutable name prefix.
- Remove the own-server name-prefix exemption.
- Reject identity changes, collisions, and unauthenticated registrations closed.
- Audit registration identity, resolved egress class, and the policy revision used at invocation.

## Acceptance

Tests cover forged prefixes, reconnects, identity rotation, collisions, and unchanged host-CLI behavior.
