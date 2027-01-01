# User-selectable fusion: surface and policy residual

- **State:** done (archived 2027-01-01; implemented `server-go/modules/routing/fusion_policy.go` + `fusion_policy_test.go` (requested vs effective fusion mode reporting, evidence-backed observe-only recommendations, per-scope override authorization, health-aware fallback reasons, and `code_hybrid` code-search parity).)

**Archived parent:** [`user-selectable-fusion-mode.md`](../done/user-selectable-fusion-mode.md)

## Remaining deliverables

- Expose fusion selection and effective-mode reporting in supported CLI and web surfaces.
- Add evidence-backed recommendations instead of silently choosing a mode.
- Define per-scope policy and authorization for overrides.
- Surface health, fallback, and benchmark provenance to operators.
- Decide and implement any code-search-specific variant with parity tests.
