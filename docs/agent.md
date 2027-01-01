# aimee Agent Reference

Call `get_help` (MCP tool) at the start of every session before doing any work.
Returns this document: current routed client commands, MCP tools, workflows,
and conventions.

---

## MCP Tools

Call these directly without CLI. All available via the MCP server.

| Tool | Purpose |
|------|---------|
| `get_help` | This document. Call at session start. |
| `search_memory query` | Server-backed retrieval over stored facts |
| `list_facts` | List all L2 facts |
| `get_host name` | Look up host from network inventory |
| `list_hosts` | List all hosts |
| `find_symbol identifier` | Find code symbol (function/class/var) with file+line |
| `delegate role prompt` | Route task to sub-agent |
| `preview_blast_radius project paths` | Impact analysis before editing |
| `record_attempt` | Log failed approach (task_context, approach, outcome, lesson) |
| `list_attempts [filter]` | List failed approaches this session |
| `create_note title content [tags]` | Create/append investigation note |
| `list_notes [tag] [limit]` | List notes |
| `search_notes query` | Search notes by content/title |
| `git_status` | Working tree status |
| `git_commit message [files]` | Stage + commit |
| `git_push [force] [mirror]` | Push to origin |
| `git_branch action [name] [base]` | create/switch/list/delete/claim/orphan |
| `git_log [count] [ref] [diff_stat]` | Commit log |
| `git_diff_summary [ref] [stat_only] [files]` | Diff summary |
| `git_pr action [title] [body] [number] [base]` | create/view/list/edit/checks/**failures**/watch/merge_status/merge/**ready**. `failures` names each failed CI job, the step that failed and the tail of its log. `create` derives title+body from your commits when omitted; `ready` = sync + push + open the PR |
| `git_pull [rebase]` | Pull from remote |
| `git_clone url [path] [branch] [depth]` | Clone repo |
| `git_stash action [message] [index]` | push/pop/apply/list/drop |
| `git_tag action [name] [message] [ref]` | create/list/delete |
| `git_fetch [prune] [remote]` | Fetch without merging |
| `git_reset [ref] [mode]` | soft/mixed/hard reset |
| `git_restore files [staged] [source]` | Restore or unstage files |
| `git_verify [action] [async] [job_id] [base]` | Project verification, health, conflicts, and PR prep |
| `git_add files \| all` | Stage, including new files (sensitive paths are dropped) |
| `git_merge ref [action] [abort_on_conflict]` | Merge a ref in; fetches it first, names conflicts, undoes itself on conflict by default |
| `git_rebase base [action] [abort_on_conflict]` | Rebase onto a branch, same conflict handling |
| `git_sync [base] [mode]` | Make this branch current with its base: resolve + fetch + rebase (or merge) + report the gap |
| `git_cherry_pick ref [action]` | Apply a commit here |
| `git_revert ref [action]` | Back a commit out |
| `git_switch ref` / `git_checkout ref \| files` | Move to a branch, or restore paths |

For merge/rebase/sync/cherry_pick/revert: omit `action` to start one; `action=continue\|abort\|skip`
drives one that stopped on a conflict. `command=pr action=create` writes its own title and body from the
branch's commits when you omit them. See [modules/git.md](modules/git.md#history-integration-merge-rebase-sync-cherry_pick-revert).

---

## Delegate

Primary agents must not use provider-native sub-agent tools such as Codex
`spawn_agent`, Claude `Agent`, or remote-agent launchers. Use the Aimee
`delegate` MCP tool for every delegated or parallel sub-task.

MCP delegate calls run in the background by default and return a `job_id`;
poll `delegate_status` for the result. CLI delegate calls remain synchronous
unless the command itself offers a background mode.

```
aimee delegate <role> "<prompt>"
aimee delegate <role> "<prompt>" --tools          # enable bash + file tools
aimee delegate <role> "<prompt>" --max-tokens N
aimee delegate <role> --prompt-file PATH          # prompt from file
aimee delegate <role> "task summary" --prompt-file PATH
```

Common roles: `code`, `review`, `explain`, `refactor`, `draft`, `summarize`,
`deploy`, `validate`, `test`, `diagnose`, `execute`

Read-only delegates use the parent session worktree. Only write-capable
delegates get sibling delegate worktrees.

---

## Memory CLI

```
aimee memory search "<query>"
aimee memory store <key> <value> --tier working|L2|L3 --kind fact|task|decision
aimee memory list [--tier T] [--kind K]
aimee memory get <id>
```

---

## Code Index

```
aimee index find <symbol>     # in this checkout
aimee index scan              # this checkout's local index
aimee index list              # projects in memory's index (default branches)
```

There are two code indexes. Code questions while working (`aimee index`, the
MCP code tools and a delegate's `code_search` and `find_symbol`) go to the
**local index** of the checkout they run in: a delegate's worktree, otherwise
the current directory's checkout. It covers the branch as it stands, uncommitted
and untracked edits included. It is parsed with tree-sitter, searched by BM25,
kept under `~/.cache/aimee/code-index/`, and refreshed on each query by
re-parsing only files whose size, mtime or inode changed. Nothing in it leaves
the machine.

The server's index is part of memory. It holds each project's default branch
only, so memories can link to code, and it answers only `--scope all`,
`--remote`, questions about another project and the graph analytics. Semantic
questions go to memory (`search_memory`); the local index has no vectors.

---

## Verification

### Verification discipline

1. **Red before green.** To claim something's broken, show the failure in the
   stock, unmodified system first, a red baseline. No red baseline, no saying
   "broken." A passing test of your fix is not admissible as evidence the original
   failed; that's treatment, not control.
2. **The deciding test can't be the one you skipped.** When the true end-to-end is
   unrunnable (e.g. a live Moonlight session), that's a stop. Downgrade to
   "hypothesis, unverified", explicitly, in those words, and do not open a
   PR-as-fix or write a root cause as fact. The thing you couldn't verify is
   exactly the thing you're most likely wrong about.
3. **Code outranks your repro.** When the system's own source contradicts your
   repro, the repro is guilty until you can explain the gap. Reading `need_context`
   and overriding it with a worse signal is backwards.

### The `git_verify` tool

The `git_verify` tool is a Swiss Army Knife for project health and Git lifecycle.

```
# Core actions
git_verify action=run                     # run project verification steps (default)
git_verify action=run async=true          # run in background, returns job_id
git_verify action=status job_id=N         # check status of background job
git_verify action=check                   # quick check of last verification state

# Diagnostics and Helpers
git_verify action=conflicts               # semantic conflict resolver with commit context
git_verify action=env                     # check environment for required project tools
git_verify action=prepare-pr [base=main]  # full PR readiness report
```

### Configuration

Define steps in `.aimee/project.yaml`:

```yaml
env_check:
  - go
  - node
  - gcc

verify:
  enforce: true
  incremental: false
  always_run_globs: Makefile,CMakeLists.txt,.aimee/project.yaml
  steps:
    - name: build
      run: make
      paths: src/**,CMakeLists.txt
    - name: test
      run: make unit-tests
      after: build
```

`incremental: true` is opt-in. With a passing baseline in
`.aimee/.last-verify`, steps with `paths:` that do not match the changed
files are reported as `SKIP`; steps without `paths:` still run. A step may set
`scope: changed` to receive `AIMEE_VERIFY_CHANGED_MATCHED`,
`AIMEE_VERIFY_CHANGED_FILES_FILE`, `AIMEE_VERIFY_BASELINE_REF`, and
`AIMEE_VERIFY_CHANGED_ALL`.

`.aimee/project.yaml` also accepts a `sandbox:` block that declares the Docker
image a sandboxed delegate runs in for this repo: a pre-baked `image:`, a
`from:`+`packages:` build, or a `dockerfile:`. See
[Delegate Sandbox](DELEGATE_SANDBOX.md).

---

## Build & Test

```
cd src && make all server                 # build shipped artifacts
cd src && make unit-tests                 # run unit tests
cd src && make lint                       # clang-format check
pkill aimee-server; cd src && make all server             # rebuild before restart
```

Binaries land at repo root (`../aimee`, `../aimee-runtime-web`, `../aimee-server`, `../aimee-kb`).

---

## Git

`aimee git <command> [primary] [key=value ...]` runs Git and GitHub operations on
aimee-server, so it works where `gh` has no login. It acts on the checkout given by
`path=` (default: the current directory), which must be a workspace registered
with the session.

```
aimee git status
aimee git commit "fix: short description"
aimee git push
aimee git sync                         # fetch + rebase onto the base branch
aimee git pr create base=testing       # title and body written from the commits
aimee git pr checks number=123        # one snapshot; run it again to poll
aimee git pr failures number=123      # failed jobs, failed step, log tail
aimee git pr merge number=123
```

`aimee git pr` actions: create, view, list, edit, checks, watch, failures,
merge_status, update_branch, ready, merge. Keys: `number=N`, `title=`, `body=`,
`base=BRANCH`, `merge_method=merge|squash|rebase`, `expected_head_sha=SHA`,
`wait=true`, `path=DIR`. `failures` prints the failing jobs' log tails.

`pr create` opens the PR for the checkout's current branch; there is no `head=`
key, so switch that checkout to the branch first. Run a command that needs its
first word (`pr`, `branch`, `commit`, `clone`, `switch`) with no arguments to see
its actions and keys.

---

## PR Workflow

```
git checkout -b feat/my-feature testing
# implement
git commit -m "feat: short description"
aimee git push
aimee git pr create base=testing title="feat: short description"
```

Feature PRs target `testing`. After CI passes, merge them into `testing`.
Only the protected promotion PR may flow from `testing` to `main`.

---

## Conventions

- Commit prefix: `fix:`, `feat:`, `chore:`. Subject ≤72 chars
- No AI attribution in commits or PR bodies
- Layer architecture: L0 Foundation → L1 Data → L2 Agent → L3 Commands
- Lower layers must not include higher-layer headers

---

## Reverse Engineering

When the optional Server-placed `reverse-engineering` module is enabled
(`AIMEE_MODULE_REVERSE_ENGINEERING=1`), read-only static inspection commands
are registered under the `re` command group (CLI `aimee re <verb>`, `/v1` RPC
`re.<verb>`, and the grouped `re` MCP tool).

```
aimee re inspect path=...                  # format detection + ranked next probes
aimee re binary path=...                   # ELF, PE, Mach-O/Fat, DWARF headers and sections
aimee re hardening path=...                # tri-state security mitigation posture
aimee re imports path=...                  # paginated imported libraries and symbols
aimee re exports path=...                  # paginated exported symbols
aimee re strings path=...                  # ASCII and UTF-16LE string extraction
aimee re go_binary path=...                # Go buildinfo, compiler, and module deps
aimee re archive path=...                  # ZIP/JAR/APK/VSIX, ASAR, and tar inspection
aimee re model_artifact path=...           # GGUF, safetensors, and static pickle opcodes
aimee re compare left=... right=...        # structural diff across two binaries or archives
aimee re disassemble path=...              # optional read-only objdump/rizin disassembly
aimee re evidence action=list|get          # retained ev_<sha256> records (tier3_untrusted)
aimee re unknowns action=list|add|resolve  # tracked investigation gaps
aimee re settings action=get|set|reset     # runtime inspection budgets (CAS expected_revision)
```

All `re` verbs are strictly read-only, run with no ambient network privilege,
enforce bounded read and zip-bomb admission limits, never execute targets or
unpickle Python pickle streams, and stamp emitted evidence `tier3_untrusted`.
See [modules/reverse-engineering.md](modules/reverse-engineering.md).

---

## Diagnostics

```
aimee status           # system health overview
aimee hud              # current session telemetry
aimee git verify       # project verification before merge
```
