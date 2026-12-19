# Suite-wide feature-liveness inventory residual

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Archived parent:** [`feature-liveness-and-background-curator-removal.md`](../done/feature-liveness-and-background-curator-removal.md)

## Delivered foundation

- The dead background skill curator is deleted, its disposition record lives at `docs/audit/dispositions/background-skill-curator.yaml`, and `scripts/check_background_skill_curator_absence.py` runs in the default lint lane.
- Foreground and operator-triggered skill workflows remain intact.

## Current gaps and remaining work

No suite-wide mechanical feature-liveness ledger exists yet across the current C + Go codebase:

- **Mechanical cluster discovery:** Inventory every production feature cluster across:
  - Go modules under `server-go/modules/` and `server-go/internal/` (plus `runtime-web/`, `control-web/`, `frontend/`);
  - retained C sources under `src/` (`src/server/`, `src/kb/`, `src/modules/`, `src/cli_*.c`);
  - `/v1` routes in `docs/gen/v1-route-descriptor.json`, CLI commands in `src/server/cli_command_defs_data.h`, and MCP tools;
  - configuration keys in `aimee-module-config` (`metadata.json`) and optional module toggles in `tests/baselines/modules/canonical-inventory.yaml`;
  - background jobs, metrics, database tables/migrations, documentation, and tests.
- **Strict liveness evidence rules:** Exclude self-registration, self-scheduling, config/schema exposure, and test-only references from liveness proof.
- **Single disposition per cluster:** Assign exactly one disposition to every discovered cluster: `retain/move`, `consolidate`, `replace-then-delete`, `delete`, or time-bounded `unknown`.
- **Accountability metadata:** Record the supported user/operator journey or non-self production consumer for retained clusters; record touch set, compatibility impact, rollback owner, reviewer, and expiry date for `replace-then-delete`, `delete`, and `unknown` entries.
- **Executable CI gate:** Add a completeness and expiry checker (patterned on `scripts/check_background_skill_curator_absence.py`) to `make lint`.

## Acceptance criteria

- A committed machine-readable ledger under `docs/audit/` covers 100% of mechanically discovered feature clusters across `server-go/`, `src/`, `runtime-web/`, `control-web/`, routes, and config keys.
- The lint checker fails if:
  - a fresh discovery pass finds an unlisted cluster;
  - any cluster lacks a valid disposition or required evidence fields; or
  - any `unknown` or `replace-then-delete` entry is past its expiry date.
- Plant-testing the checker (injecting an unclassified cluster or expired entry) fails deterministically.
