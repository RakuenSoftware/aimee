# mTLS transport performance: rollout evidence

- **State:** rejected (2027-01-01; moved from `pending/` — cannot be finished in current repository/environment state).

**Archived parent:** [`mtls-transport-performance.md`](../done/mtls-transport-performance.md)

## Remaining deliverables

- Complete the 10k-profile performance matrix and publish reproducible artifacts.
- Run and evaluate the 24-hour rollout cohorts with failure and rollback accounting.
- Decide the gzip default from measured CPU/bandwidth/latency results.
- Gate HTTP/2 and P6 promotion on the documented thresholds.
- Record the final default, rollback trigger, and operator runbook.

## Rejection rationale (2027-01-01)

Requires 10k-profile live transport benchmarks and 24-hour staged production rollout cohorts with failure/rollback accounting across server and KB.
