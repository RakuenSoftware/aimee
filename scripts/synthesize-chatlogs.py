#!/usr/bin/env python3
"""Backfill Claude Code (.jsonl) chatlogs into Aimee's whole-session memory synthesis queue.

Discards tool_result dumps, thinking traces, attachments, sidechains, and harness
boilerplate client-side while preserving:
- the latest compaction summary (dense arc of long /goal marathons),
- all human turns + final assistant replies,
- substantive autonomous milestone replies across Goal check-in / Stop hook boundaries,
- a compact 1-line ledger of mutating/verifying actions (edited files, key commands, PRs).

Each session is submitted as ONE intact whole-session conversation (zero chunking)
to POST /v1/memory/synthesize-chatlog.
"""
from __future__ import annotations

import argparse
import glob
import json
import os
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path

SKIP_PREFIXES = (
    "<task-notification>",
    "<system-reminder>",
    "<command-message>",
    "<command-name>",
    "<local-command-",
    "Base directory for this skill:",
)
MILESTONE_PREFIXES = ("Goal check-in:", "Stop hook feedback:")
COMPACT_PREFIX = "This session is being continued from a previous conversation"
READONLY_CMD_HEADS = (
    "ls ", "cat ", "rg ", "grep ", "head ", "tail ", "sed ", "nl ", "find ", "wc ", "stat ",
    "pwd", "which ", "echo ", "printf ", "git status", "git diff", "git log",
)
MAX_ACTIONS_PER_TURN = 12


def summarize_tool_use(name: str, inp: dict) -> str | None:
    lname = name.lower()
    if lname in ("edit", "write", "multiedit", "edit_file", "write_file"):
        fp = inp.get("file_path") or inp.get("path") or inp.get("Path") or ""
        if fp:
            return f"edited:{os.path.basename(str(fp))}"
    elif lname in ("bash", "run_command"):
        cmd = str(inp.get("command") or inp.get("CommandLine") or "").strip()
        if not cmd:
            return None
        first_line = cmd.splitlines()[0].strip()
        if any(first_line.startswith(p) for p in READONLY_CMD_HEADS):
            return None
        if len(first_line) > 72:
            first_line = first_line[:69] + "..."
        return f"cmd:{first_line}"
    elif "git" in lname:
        cmd = inp.get("command") or inp.get("action") or ""
        sub = inp.get("action") or ""
        if cmd in ("commit", "push", "pr", "merge", "branch"):
            return f"git:{cmd}{(' ' + str(sub)) if sub and sub != cmd else ''}"
    return None


def extract_session(jsonl_path: Path) -> tuple[str, list[dict]]:
    """Extract (latest_compaction_summary, turns) from a Claude Code JSONL session."""
    turns: list[dict] = []
    compaction_summary = ""
    cur_user: str | None = None
    cur_asst: str | None = None
    cur_actions: list[str] = []
    seen_actions: set[str] = set()
    pending_tool_actions: dict[str, int] = {}

    def flush_turn() -> None:
        nonlocal cur_user, cur_asst, cur_actions, seen_actions, pending_tool_actions
        if cur_user is not None:
            entry: dict = {"user": cur_user, "assistant": cur_asst or ""}
            if cur_actions:
                entry["actions"] = cur_actions[:MAX_ACTIONS_PER_TURN]
            turns.append(entry)
        cur_user = None
        cur_asst = None
        cur_actions = []
        seen_actions = set()
        pending_tool_actions = {}

    def add_action(label: str, tool_id: str | None = None) -> None:
        if label in seen_actions or len(cur_actions) >= MAX_ACTIONS_PER_TURN:
            return
        seen_actions.add(label)
        cur_actions.append(label)
        if tool_id:
            pending_tool_actions[tool_id] = len(cur_actions) - 1

    with jsonl_path.open("r", encoding="utf-8", errors="replace") as fh:
        for line in fh:
            if not line.strip():
                continue
            try:
                rec = json.loads(line)
            except json.JSONDecodeError:
                continue
            if not isinstance(rec, dict):
                continue
            if rec.get("isMeta") or rec.get("isSidechain"):
                continue
            rtype = rec.get("type")
            msg = rec.get("message")
            if not isinstance(msg, dict):
                continue
            content = msg.get("content")

            # Capture latest compaction summary (subsumes earlier compactions).
            if rec.get("isCompactSummary") or (
                rtype == "user" and isinstance(content, str) and content.startswith(COMPACT_PREFIX)
            ):
                summary_text = content if isinstance(content, str) else ""
                if summary_text.strip():
                    compaction_summary = summary_text.strip()
                continue

            if rtype == "user":
                # Check tool_result error flags for previously recorded mutating actions.
                if isinstance(content, list):
                    for b in content:
                        if isinstance(b, dict) and b.get("type") == "tool_result":
                            tid = b.get("tool_use_id")
                            if tid in pending_tool_actions and b.get("is_error"):
                                idx = pending_tool_actions[tid]
                                if not cur_actions[idx].endswith("[err]"):
                                    cur_actions[idx] += " [err]"
                text = ""
                if isinstance(content, str):
                    text = content.strip()
                elif isinstance(content, list):
                    parts = [
                        b.get("text", "").strip()
                        for b in content
                        if isinstance(b, dict) and b.get("type") == "text"
                    ]
                    text = "\n".join(p for p in parts if p)
                if not text or text.startswith("/") or text.startswith(SKIP_PREFIXES):
                    continue
                if "<memory_data" in text or "<approved_procedures" in text:
                    continue
                if text.startswith(MILESTONE_PREFIXES):
                    # Autonomous /goal boundary: preserve substantive milestone reply
                    # rather than overwriting it on the next autonomous step.
                    if cur_asst and len(cur_asst) >= 120:
                        if cur_user is not None:
                            flush_turn()
                        else:
                            entry = {"user": "[autonomous milestone]", "assistant": cur_asst}
                            if cur_actions:
                                entry["actions"] = cur_actions[:MAX_ACTIONS_PER_TURN]
                            turns.append(entry)
                            cur_asst = None
                            cur_actions = []
                            seen_actions = set()
                            pending_tool_actions = {}
                    continue
                if cur_user is not None:
                    flush_turn()
                cur_user = text
                cur_asst = None
            elif rtype == "assistant":
                if isinstance(content, list):
                    texts: list[str] = []
                    for b in content:
                        if not isinstance(b, dict):
                            continue
                        bt = b.get("type")
                        if bt == "text" and isinstance(b.get("text"), str) and b["text"].strip():
                            texts.append(b["text"].strip())
                        elif bt == "tool_use" and isinstance(b.get("input"), dict):
                            act = summarize_tool_use(str(b.get("name", "")), b["input"])
                            if act:
                                add_action(act, str(b.get("id") or ""))
                    if texts:
                        cur_asst = "\n".join(texts)

    if cur_user is not None:
        flush_turn()
    elif cur_asst and len(cur_asst) >= 120:
        entry = {"user": "[autonomous milestone]", "assistant": cur_asst}
        if cur_actions:
            entry["actions"] = cur_actions[:MAX_ACTIONS_PER_TURN]
        turns.append(entry)

    return compaction_summary, turns


def infer_project(jsonl_path: Path) -> str:
    parent = jsonl_path.parent.name
    if parent.startswith("-"):
        segs = [s for s in parent.split("-") if s]
        return segs[-1] if segs else parent
    return parent


def load_proxy_token() -> str:
    tok = os.environ.get("AIMEE_PROXY_TOKEN", "").strip()
    if tok:
        return tok
    env_file = Path.home() / ".config" / "aimee" / "proxy.env"
    if env_file.is_file():
        for line in env_file.read_text(encoding="utf-8", errors="replace").splitlines():
            line = line.strip()
            if line.startswith("AIMEE_PROXY_TOKEN="):
                return line.split("=", 1)[1].strip().strip('"').strip("'")
    return ""


def post_json(base_url: str, payload: dict, token: str = "") -> dict:
    url = base_url.rstrip("/") + "/v1/memory/synthesize-chatlog"
    data = json.dumps(payload).encode("utf-8")
    headers = {"Content-Type": "application/json"}
    if token:
        headers["Authorization"] = f"Bearer {token}"
    req = urllib.request.Request(url, data=data, headers=headers, method="POST")
    with urllib.request.urlopen(req, timeout=60) as resp:
        return json.loads(resp.read().decode("utf-8") or "{}")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument(
        "paths",
        nargs="*",
        default=[os.path.expanduser("~/.claude/projects")],
        help="JSONL files or directories to scan (default: ~/.claude/projects)",
    )
    ap.add_argument(
        "--endpoint",
        default=os.environ.get("AIMEE_PROXY_URL", "http://127.0.0.1:8911"),
        help="Aimee local proxy or server URL (default: http://127.0.0.1:8911)",
    )
    ap.add_argument("--status", action="store_true", help="Print synthesis worker status and exit")
    ap.add_argument(
        "--facts",
        action="store_true",
        help="Query user typed facts (or graph relations when --query is set) and exit",
    )
    ap.add_argument("--query", default="", help="Optional graph query when using --facts")
    ap.add_argument("--dry-run", action="store_true", help="Extract and report sizes without posting")
    ap.add_argument("--force", action="store_true", help="Re-synthesize even if already in ledger")
    ap.add_argument("--limit", type=int, default=0, help="Max sessions to submit (0 = all)")
    ap.add_argument(
        "--min-turns",
        type=int,
        default=2,
        help="Skip trivial sessions with fewer than N turns and no compaction summary (default: 2)",
    )
    ap.add_argument(
        "--min-age-mins",
        type=int,
        default=30,
        help="Only mine/delete completed sessions idle for at least N minutes (default: 30)",
    )
    ap.add_argument(
        "--delete-mined",
        action="store_true",
        help="Delete local .jsonl files confirmed mined by the server (respects --min-age-mins)",
    )
    args = ap.parse_args()

    token = load_proxy_token()

    if args.status:
        print(json.dumps(post_json(args.endpoint, {"action": "status"}, token), indent=2))
        return 0

    if args.facts:
        payload: dict = {"action": "facts", "limit": args.limit or 20}
        if args.query:
            payload["query"] = args.query
        print(json.dumps(post_json(args.endpoint, payload, token), indent=2))
        return 0

    files: list[Path] = []
    for raw in args.paths:
        p = Path(raw)
        if p.is_file() and p.suffix == ".jsonl":
            files.append(p)
        elif p.is_dir():
            files.extend(Path(f) for f in glob.glob(str(p / "**" / "*.jsonl"), recursive=True))
    # Mine oldest completed conversations first.
    files.sort(key=lambda p: p.stat().st_mtime)

    now = time.time()
    min_age_secs = max(0, args.min_age_mins) * 60

    if args.delete_mined:
        deleted = 0
        kept_active = 0
        kept_unmined = 0
        for f in files:
            if now - f.stat().st_mtime < min_age_secs:
                kept_active += 1
                continue
            try:
                chk = post_json(args.endpoint, {"action": "check", "session_id": f.stem}, token)
            except (urllib.error.URLError, OSError) as exc:
                print(f"ERROR checking {f.stem}: {exc}", file=sys.stderr)
                return 1
            if chk.get("mined"):
                if args.dry_run:
                    print(f"[dry-run] would delete mined chatlog: {f}")
                else:
                    f.unlink(missing_ok=True)
                    print(f"deleted mined chatlog: {f}")
                deleted += 1
            else:
                kept_unmined += 1
        print(
            f"Done: deleted={deleted} kept_active={kept_active} "
            f"kept_unmined={kept_unmined} total_files={len(files)}"
        )
        return 0

    submitted = 0
    skipped = 0
    skipped_active = 0
    for f in files:
        if args.limit > 0 and submitted >= args.limit:
            break
        if now - f.stat().st_mtime < min_age_secs:
            skipped_active += 1
            continue
        compaction, turns = extract_session(f)
        if len(turns) < args.min_turns and not compaction:
            skipped += 1
            continue
        project = infer_project(f)
        session_id = f.stem
        est_bytes = len(compaction) + sum(
            len(t["user"]) + len(t["assistant"]) + sum(len(a) for a in t.get("actions", []))
            for t in turns
        )
        if args.dry_run:
            print(
                f"[dry-run] {project}/{session_id}: {len(turns)} turns, "
                f"compact={len(compaction)//1024}KB, total={est_bytes/1024:.1f} KB (~{est_bytes//4} tok)"
            )
            submitted += 1
            continue
        payload: dict = {
            "session_id": session_id,
            "project": project,
            "turns": turns,
            "force": args.force,
        }
        if compaction:
            payload["compaction_summary"] = compaction
        try:
            res = post_json(args.endpoint, payload, token)
            print(f"{project}/{session_id}: {json.dumps(res)}")
            submitted += 1
        except (urllib.error.URLError, OSError) as exc:
            print(f"ERROR {project}/{session_id}: {exc}", file=sys.stderr)
            return 1

    print(
        f"Done: submitted={submitted} skipped_trivial={skipped} "
        f"skipped_active={skipped_active} total_files={len(files)}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
