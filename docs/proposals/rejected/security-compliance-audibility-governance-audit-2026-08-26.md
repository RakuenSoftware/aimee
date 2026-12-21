# Proposal: Security, compliance, audibility, and governance assurance program

- **State:** rejected
- **Original audit baseline:** `origin/testing` at `6a1b61a99c9cac5273ccf6c26d2a6a185a6985bd` (2026-08-26)
- **Original owner:** Product Security, with the boundary owners named by each finding
- **Rejection date:** 2026-12-11

## Rejection rationale (2026-12-11)

This document is a **point-in-time source audit report** from 2026-08-26 whose actionable technical findings have either been **shipped and verified** or are tracked in dedicated pending proposals:

1. **Source remediations (ACG-001 through ACG-031) shipped.** The original remediation branch closed both Critical findings (`ACG-001` authenticated KB startup / mTLS, `ACG-026` argv-only MCP Git path discovery and shell-quoting lint), dependency vulnerabilities (`ACG-005`, `ACG-010`), build/release hardening (`ACG-004`, `ACG-009`, `ACG-021`, `ACG-024`, `ACG-027`), canonical WORM v2 hashing and failure-closed audit/config/CSPRNG paths (`ACG-002`, `ACG-003`, `ACG-006`, `ACG-029`, `ACG-030`), workspace path confinement and skill/artifact trust (`ACG-013`, `ACG-016`, `ACG-028`), session-scoped hook tokens (`ACG-017`, `src/hook_session_token.c`), integrity ingress (`ACG-014`, `src/integrity_ingress.c`), and cross-store subject erasure intents/receipts (`ACG-031`, `server-go/modules/aimee/families/schema_subject_erasure*.sql`, `schema_personal_memory_erasure.sql`).
2. **ACG-018 production activation residual is now CI-gated.** The sole remaining technical residual listed in the audit (`ACG-018`: proof that the egress Vault helper handoff, parent attestation, and non-dumpable process protection are active) is now enforced in the T3 Docker CI gate by `tests/e2e/egress-vault-e2e.py` (see [egress module](../../modules/egress.md)).
3. **Remaining technical governance, audit, tenant, and privacy work lives in dedicated proposals:**
   - Default-on server WORM authority, enforcer capture completeness, `policy_rev` binding, privileged sealer sidecar, and `aimee audit attest`: [`governance-attestable-enforcement.md`](../pending/governance-attestable-enforcement.md)
   - Unified governance posture profiles, `require_approval` verdict, and operator autonomy kill switch: [`governance-policy-surface-and-posture.md`](../pending/governance-policy-surface-and-posture.md)
   - Per-agent principals, delegation chains, fleet registry, and Go-owned artifact trust policy: [`governance-agent-identity-and-artifact-trust.md`](../pending/governance-agent-identity-and-artifact-trust.md)
   - Unified Go `ContentVisibilityDecision` across `execution-policy`, `workspace`, `postgres`, and `memory`: [`per-user-content-scope-visibility.md`](../pending/per-user-content-scope-visibility.md)
   - Unified `/v1/audit/activity` surface with actor/tenant isolation: [`operator-audit-activity-residual.md`](../pending/operator-audit-activity-residual.md)
   - Full `privacy` module (subject-data registry, CI coverage latch, plan/approve/execute/verify, export, restriction): [`privacy-data-subject-rights-module.md`](../pending/privacy-data-subject-rights-module.md)
4. **ACG-019/020 organizational cadence items are operational procedures, not codebase proposals.** Exporting live GitHub branch/ruleset/environment settings, assigning human reviewers, and executing quarterly restore/incident drills belong in operational runbooks (`docs/DATA_GOVERNANCE.md`, `docs/SECURITY.md`), not a pending engineering proposal.

## Original context and finding summary (preserved for audit trail)

Two independent audit passes over `origin/testing` at `6a1b61a99c9cac5273ccf6c26d2a6a185a6985bd` (2026-08-26) identified **31 findings** (2 Critical, 11 High, 17 Medium, 1 Low) across authentication, WORM audit capture/integrity, supply chain, dependencies, JWKS SSRF, PostgreSQL hardening, tenant isolation, audit confidentiality, filesystem authorization, autonomous integrity gating, artifact trust, hook/delegate identity, egress governance, change governance, compliance readiness, build parity, MCP SSE availability, gateway pairing, fuzzing, assurance claims, shell quoting, binary hardening, config fail-open, CSPRNG fail-open, and data retention/erasure.

All 31 findings were source-remediated and verified on Linux/GCC 14/PostgreSQL 18 (unit tests, sanitizers, P1 RLS gate, hardening checks, `govulncheck`, npm audit, fuzz targets, and disposable PostgreSQL erasure/egress tests) before this report was archived here.
