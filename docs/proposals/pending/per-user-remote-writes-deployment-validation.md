# Proposal: Per-user remote writes — composed deployment validation residual

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Archived parents:** [`per-user-remote-writes-authz.md`](../done/per-user-remote-writes-authz.md) and [`per-user-remote-writes-authz.acceptance.md`](../done/per-user-remote-writes-authz.acceptance.md).
- **Charter roles:** Constrain-Verify / Gate-Promote.

## Delivered foundation

OIDC and PAM login, subject/team/tier grants, KB-signed single-use write tokens, Server-side enforcement, operator grant commands (`aimee-kb`), and individual custody/enforcement test rigs are shipping. The archived acceptance ledger maps every original §11 criterion to component and rig evidence.

## Remaining work

Prove the four cross-service boundaries that the archived ledger currently composes from separate test rigs inside **one uninterrupted, production-shaped deployment harness** (`tests/e2e/`):

1. **Uninterrupted end-to-end write flow.** Run PAM login → KB single-use write-token mint → authenticated Server `/v1` write as one uninterrupted flow against the deployed Server and KB compositions (`compose.yaml` / `compose.server.yaml` / `compose.kb.yaml` with separate PostgreSQL and Vault stores).
2. **Real Vault custody and published JWKS `kid` verification.** Mint the enforcement token using the configured Vault-custodied KB management key (not a locally generated fixture key) and verify the exact `kid` through the live published KB JWKS endpoint.
3. **Hardened deployment tier.** Execute the composed flow in the hardened deployment profile (non-superuser runtime DB roles, mTLS/TLS transport, non-loopback network separation) rather than only a development topology.
4. **Live key rotation and JWKS outage fail-closed recovery.** Induce both a rotated-away `kid` and an unreachable KB JWKS endpoint in the live stack, proving bounded JWKS cache behavior, fail-closed rejection of invalid/unverifiable tokens, and clean recovery once JWKS returns with the rotated key set.

## Acceptance criteria

- A single CI-invocable harness under `tests/e2e/` (runnable alongside `deployment-matrix.py` and `egress-vault-e2e.py`) stands up an isolated production-shaped Server + KB stack, executes all four scenarios above, tears down cleanly with zero shared credential or state leakage, and emits a redacted JSON evidence summary (no tokens, private keys, or credentials in logs/artifacts).
- Negative assertions prove: forged/replayed tokens, rotated-away `kid`s, and expired-cache writes during JWKS outage are rejected closed with `401`/`403` and recorded in audit without executing the mutation.
