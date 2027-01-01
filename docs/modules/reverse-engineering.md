# reverse-engineering module

## Purpose and non-goals

`reverse-engineering` is an optional Server-placed Go module that gives agents and operators
bounded, read-only static inspection of compiled binaries, archives, Electron ASAR bundles, and
machine-learning model artifacts. It runs as an isolated multicall process
(`aimee-module-reverse-engineering`) over the local event bus under `installModuleNetworkGuard()`,
with no ambient network access and no database linkage.

It owns format triage, ELF/PE/Mach-O/Fat/DWARF static inspection, binary hardening posture,
import/export enumeration, string extraction, Go buildinfo decoding, zip-bomb-guarded archive
inspection, static GGUF/safetensors/pickle-opcode inspection (never unpickling), evidence retention
with delivery-budget paging, investigation Unknowns, runtime budget settings, and an optional
read-only external disassembler seam (`objdump` or `rizin`).

It does not execute target binaries, inject into live processes, mutate executables, open network
sockets, or promote observed facts into authoritative memory.

## Public contracts

The module declares its public command surface once over the shared event-bus command discovery
contract (`ring.StageDescribeCommands`), so CLI (`aimee re <verb>`), `/v1` RPC (`re.<verb>`), MCP
(`re` grouped tool), and ACP route from one canonical registration:

| Stage | Kind | Request | Response |
|---|---|---|---|
| `reverse-engineering-command` (1) | 13313 | `ring.EncodeCommand(verb, json_args)` | `ring.EncodeCommandResult(json_body)` |
| `public-command-discovery` (255) | 13567 | `DCMD` v2 | `DCMR` v2 declaring `re.*` verbs |

Declared verbs under group `re`: `inspect`, `binary`, `hardening`, `imports`, `exports`, `strings`,
`go_binary`, `archive`, `model_artifact`, `compare`, `evidence`, `unknowns`, `settings`, and
`disassemble`.

Every inspection emits a content-addressed `Evidence` record (`ev_<sha256>`) stamped
`provenance_tier: "tier3_untrusted"` with explicit `coverage` (`complete` | `partial` | `unknown`).
Admission limits refuse with structured `details.limit` metadata; delivery budgets
(`delivery_budget_bytes`, default 32 KiB) never refuse and instead retain complete Evidence in the
session ledger while returning a summary and `re.evidence` paging cursor.

## Dependencies and consumers

- `module-runtime`: supplies bus registration, stage dispatch, and process lifecycle.

The host command registry (`src/module_commands.c`) discovers and dispatches `re.*` verbs
generically over the event bus; no module-specific C glue is required.

## Providers and readiness

Built-in static inspection (`re.inspect`, `re.binary`, `re.hardening`, `re.imports`, `re.exports`,
`re.strings`, `re.go_binary`, `re.archive`, `re.model_artifact`, `re.compare`, `re.evidence`,
`re.unknowns`, `re.settings`) uses the Go standard library only and is ready immediately at module
attach.

`re.disassemble` uses an optional read-only external backend configured via `AIMEE_RE_BACKEND_BIN`
and `AIMEE_RE_BACKEND_KIND` (`objdump` or `rizin`). When unconfigured, `re.disassemble` returns a
typed `prerequisite_unavailable` error with `ask_user_first: true` while leaving all built-in
inspections usable.

## Configuration and activation

- `runtime_toggle.supported`: `false`; `reverse-engineering` is optional and default-off. Enable it
  at container start with `AIMEE_MODULE_REVERSE_ENGINEERING=1` (`deploy/container/optional-modules-lib.sh`).

Launch environment seeds (also adjustable atomically at runtime via `re.settings` with
compare-and-set `expected_revision`):

- `AIMEE_RE_DELIVERY_BUDGET_BYTES` (default 32 KiB)
- `AIMEE_RE_MAX_FILE_BYTES` (default 64 MiB, ceiling 512 MiB)
- `AIMEE_RE_MAX_ENTRIES` (default 65,536)
- `AIMEE_RE_MAX_STRINGS` (default 4,096)
- `AIMEE_RE_MAX_ARCHIVE_ENTRIES` (default 16,384)
- `AIMEE_RE_MAX_INFLATE_BYTES` (default 64 MiB)
- `AIMEE_RE_MAX_INFLATE_RATIO` (default 64)
- `AIMEE_RE_BACKEND_TIMEOUT_MS` (default 30,000 ms)
- `AIMEE_RE_MAX_BACKEND_OUTPUT_BYTES` (default 4 MiB)

## Surfaces

All `re.*` commands declare `CLI | RPC | MCP | ACP` surfaces with `MCPDiscoverable` visibility so
enabling the module adds zero upfront tokens to the Tier-0 MCP catalog.

## Data and migrations

`EvidenceLedger` in `server-go/modules/reverse-engineering/evidence.go` retains content-addressed
`Evidence` records (`ev_<sha256>`) and `UnknownEntry` revisions (`unk_NNNN`) strictly in process
memory under a hard `defaultLedgerMaxBytes` (64 MiB) retention ceiling with fail-closed admission
and no silent eviction. Operators inspect, export, or clear retained state explicitly through
`re.evidence` (`action=list|get|page|export|reset`) and `re.unknowns`. The module owns no
PostgreSQL or SQLite tables, schema migrations, or host-persisted state files, so enabling or
removing it requires no database migration.

## Security and privacy

Every inspected artifact is treated as hostile untrusted input:

- Ambient network privilege is removed at process start via `installModuleNetworkGuard()`.
- File reads enforce regular-file checks and bounded streaming reads (`max_file_bytes`).
- Archive inspection enforces entry-count, decompressed-byte, and compression-ratio zip-bomb guards.
- Python pickle inspection walks opcodes statically and never executes or unpickles objects.
- `re.disassemble` refuses non-static/mutating modes fail-closed and runs external tools with
  bounded stdout/stderr buffers and deadlines.
- Returned Evidence is always stamped `provenance_tier: "tier3_untrusted"`.

## Supported journeys

1. First-contact triage: `re.inspect` hashes the file, identifies format candidates, and returns
   ranked next probes.
2. Deep static inspection: `re.binary`, `re.hardening`, `re.imports`, `re.exports`, `re.go_binary`,
   `re.strings`, `re.archive`, and `re.model_artifact` return bounded Evidence; oversized results
   retain complete Evidence and page via `re.evidence`.
3. Cross-version diffing and gap tracking: `re.compare` compares two retained Evidence records with
   explicit coverage qualifiers; `re.unknowns` tracks open and resolved questions.

## Tests and failure behavior

`server-go/modules/reverse-engineering/module_test.go` verifies command declaration wire framing,
real ELF/Go binary inspection, hardening tri-state output, admission-limit `required_value`
reporting, delivery-budget retention and paging, ZIP/ASAR/zip-bomb guards, GGUF/safetensors/static
pickle scanning, coverage-aware comparison, Unknowns lifecycle, CAS settings updates, and backend
policy/prerequisite refusals.

## Operational diagnostics

Every failure returns a structured `ErrorEnvelope` containing `category`, `code`, `operation`,
`retry_class`, `remediation`, and (when applicable) `limit` or `provider_outcome` (distinguishing
`launch_refusal`, `timeout`, `cancelled`, `signal`, and `non_zero_exit` with bounded stderr).

## Compatibility

Command verbs (`re.*`), `ring.StageDescribeCommands` v2 framing, `ring.EncodeCommand` framing, and
the `Evidence` / `ErrorEnvelope` JSON shapes are the module's compatibility contracts.

## Extension and removal

Removing `reverse-engineering` requires only leaving `AIMEE_MODULE_REVERSE_ENGINEERING` unset; no
core module depends on it. New static format readers or read-only backends extend
`server-go/modules/reverse-engineering/` and register in `src/modules/reverse-engineering/module.yaml`.
