# Proposal: Proposal-supersession hygiene: same-commit move + a documented rule

- **State:** rejected
- **Rejected:** 2026-12-11

## Rejection rationale (2026-12-11)

Rejected as **substantially implemented and superseded** by the repository's current contributor guide and automated proposal-hygiene lint suite:

1. **`CONTRIBUTING.md` now exists** at repository root (`CONTRIBUTING.md`) and documents contributor norms, `docs/proposals/` checks, and guard/exception rules.
2. **Supersession / premise-drift detection is already implemented in `scripts/check-proposal-reconcile.py`.** Beyond Check A (terminal-done vs folder consistency) and Check B (acceptance-block schema), Check C (`premise-drift`) already detects unresolvable backtick-quoted source paths and test/script targets in proposals, supports `--strict`, and includes `--plant-test` self-verification.
3. **Link and manifest reconciliation gates are implemented and active.** `scripts/check-proposal-links.py` (with `--plant-test`) enforces zero dead proposal links across `docs/PROPOSALS.md` and `docs/proposals/pending/`, and `scripts/check_pending_audit_manifest.py` validates lifecycle reconciliation against dated `PENDING_AUDIT_*.tsv` snapshots (`2026-07-26`, `2026-08-04`, `2026-08-13`, `2026-10-08`).
4. **The one-time sweep** has been executed across the dated audit passes, including the 2026-10-08 memory reconciliation (`docs/proposals/MEMORY_RECONCILIATION_2026-10-08.md`) and the 2026-12-11 pending-proposal audit.

## Original summary (retained for historical reference)

This proposal addressed lingering superseded proposals in `docs/proposals/pending/` by proposing three deliverables: adding a root `CONTRIBUTING.md` stating the same-commit move rule for superseded proposals, extending `scripts/check-proposal-reconcile.py` to detect proposals whose declared subject/anchors no longer resolve, and performing a one-time sweep of `docs/proposals/pending/`.
