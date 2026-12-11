# Proposal: the 21 CLI methods the served argument spec cannot describe

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Residual of:** the served thin-client argument specs (PR #2821); complements [`server-driven-thin-client.md`](server-driven-thin-client.md)
- **Date:** 2026-08-20
- **Charter roles:** Constrain-Verify / Gate-Promote
- **Scope:** the 21 of 181 CLI-reachable methods that still build their request body from a compiled marshaller in `src/cli_v1_routes*.c` rather than a served spec in `src/server/cli_argspec_defs_data.h`.

## Why this exists

PR #2821 moved 160 of 181 CLI-reachable methods onto argument specs served from `GET /v1/cli/manifest` (`src/server/cli_argspec_defs_data.h`), so a command absent from an installed thin client runs end to end against a newer server. The remaining 21 are each blocked by something the declarative spec vocabulary deliberately cannot express, and each block requires an explicit CLI contract decision.

**Read the header comment in `src/server/cli_argspec_defs_data.h` first.** It records the exact vocabulary boundary and the four historical corrections that shaped it.

## The line the vocabulary holds

> A field's rule may depend on ITS OWN value, its own flags, named client facts the SERVER asked for, and the invocation's ARITY. It may not depend on ANOTHER FIELD's value, and it may not compute one.

## Non-goals

This proposal does not propose a policy language, a general expression evaluator, an environment reader, or a second argv parser in the served spec. Keeping served specs strictly declarative prevents the server from shipping executable parsing logic over the wire.

## Group 1: six methods whose file contents go in the body

`delegate`, `delegate.launch`, `roundtable.review`, `skill.create`, `skill.edit`, `vault.unlock`

- **Blocked by:** the client must read a local file (or vault key material) and place its bytes in the request body.
- **Why not a `file_contents` spec source:** allowing a server-supplied spec to choose which argv slot becomes a local file read would turn any compromised server into an arbitrary client-file exfiltration primitive (`aimee kb search /etc/passwd`).
- **Intended resolution:** once whole-tree indexing and pruning (owned by the server/workspace/memory Go modules) keep every worktree synced server-side, these commands send a path/tree reference instead of raw file bytes (or use the explicit workspace reverse-channel where local bytes are required). Do **not** add `file_contents` to the argspec language.
- **Open dependency:** whole-tree indexing and explicit index-pruning ownership so worktree indexes cannot grow unbounded.

## Group 2: seven methods that parse argv themselves

`git.cli`, `git.verify`, `index.ast_grep`, `tool.call`, `memory.supersede`, `skill.autostub`, `skill.lifecycle`

- **Blocked by:** these marshallers loop over `argv` with bespoke grammars (`key=value` pairs, in-place string mutation, `--status` special cases, refusal on missing `=`, inline-only `--flag=value`) instead of calling `cli_args_parse`.
- **Observable difference:** they accept `--snapshot X` but reject `--snapshot=X`, whereas `cli_args_parse` (and every served spec) accepts both.
- **Unblock path:** convert each marshaller to `cli_args_parse` as an explicit, announced accepted-syntax widening, verified against the `--flag=value` differential test samples.

## Group 3: seven methods that need a cross-field rule

| Method | Cross-field rule |
| --- | --- |
| `cron.enable`, `cron.disable` | send `job_id` OR `all: true`, and refuse when neither is given |
| `trigger.fire` | `--source` AND (`--task` OR `--proposal`) |
| `primary.set` | `--show` / `--clear` / positional select three different methods, not three fields |
| `delegate.status` | `job_ids` (array) or `job_id` (scalar), by argument count |
| `catalog.show` | splits `provider:model` on `:` and truncates at 64 bytes |
| `index.span` | positional index depends on whether an earlier argument parses as a number |

- **Blocked by:** each consults or computes from another field's value (the same reason `skill.archive` is excluded).
- **Unblock path:** remove the cross-field dependency at the CLI/server contract boundary (e.g., send both fields and let the owning server module reject invalid combinations, or split distinct verbs), rather than adding cross-field conditionals to the spec language.

## Group 4: one cost decision

`get_help`

- **Blocked by:** pure argv with no client state or branching, but uses an atypical MCP envelope (`help.get`, constant `tool`, nested `arguments`, no `protocol_version`) requiring envelope-suppression machinery used by only one method.
- **Unblock path:** revisit only if a second method requires the same envelope shape, or align `get_help` onto the standard envelope.

## Independent slices

1. **Whole-tree indexing & pruning** (unblocks Group 1).
2. **Per-method `cli_args_parse` conversion** (unblocks Group 2; each lands with differential samples and is announced as a syntax widening).
3. **Per-method cross-field removal** (unblocks Group 3; each is an explicit CLI/server contract change).
4. **`get_help` alignment** (unblocks Group 4 if/when justified).

## Acceptance criteria

Any slice that moves a method from a compiled marshaller in `src/cli_v1_routes*.c` to a served spec in `src/server/cli_argspec_defs_data.h` must:

- add the spec and differential samples to `test_cli_argspec`, verifying identical output between the compiled marshaller and the spec interpreter over identical `argv`;
- sample every arity implied by the spec (`1..n+1`), the `--flag=value` form, and boundary/refusal inputs;
- keep `scripts/check_argspec_numeric_parity.py` green;
- plant-test the check (inject a violation and confirm the test fails); and
- pass `make -C src verify-ci` (including `build-integrity` and `integration-tests`).
