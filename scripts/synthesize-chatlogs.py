#!/usr/bin/env python3
"""Backfill Claude Code (.jsonl) chatlogs into Aimee's whole-session memory synthesis queue.

Discards tool_use/tool_result dumps, thinking traces, attachments, sidechains,
and harness boilerplate client-side so each session is submitted as ONE intact
human-turn conversation (zero chunking) to POST /v1/memory/synthesize-chatlog.
"""
from __future__ import annotations

import argparse
import glob
import json
import os
import sys
import urllib.error
import urllib.request
from pathlib import Path

SKIP_PREFIXES = (
    "<task-notification>",
    "<system-reminder>",
    "<command-message>",
    "<command-name>",
    "<local-command-",
    "Goal check-in:",
    "Stop hook feedback:",
    "Base directory for this skill:",
    "This session is being continued from a previous conversation",
)


def extract_turns(jsonl_path: Path) -> list[dict[str, str]]:
    """Extract (user, final_assistant) pairs from a Claude Code JSONL session."""
    turns: list[dict[str, str]] = []
    cur_user: str | None = None
    cur_asst: str | None = None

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
            if rtype == "user":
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
                if cur_user is not None:
                    turns.append({"user": cur_user, "assistant": cur_asst or ""})
                cur_user = text
                cur_asst = None
            elif rtype == "assistant" and cur_user is not None:
                if isinstance(content, list):
                    parts = [
                        b.get("text", "").strip()
                        for b in content
                        if isinstance(b, dict)
                        and b.get("type") == "text"
                        and isinstance(b.get("text"), str)
                        and b.get("text", "").strip()
                    ]
                    if parts:
                        cur_asst = "\n".join(parts)
    if cur_user is not None:
        turns.append({"user": cur_user, "assistant": cur_asst or ""})
    return turns


def infer_project(jsonl_path: Path) -> str:
    parent = jsonl_path.parent.name
    if parent.startswith("-"):
        segs = [s for s in parent.split("-") if s]
        return segs[-1] if segs else parent
    return parent


def post_json(base_url: str, payload: dict) -> dict:
    url = base_url.rstrip("/") + "/v1/memory/synthesize-chatlog"
    data = json.dumps(payload).encode("utf-8")
    req = urllib.request.Request(
        url, data=data, headers={"Content-Type": "application/json"}, method="POST"
    )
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
    ap.add_argument("--dry-run", action="store_true", help="Extract and report sizes without posting")
    ap.add_argument("--force", action="store_true", help="Re-synthesize even if already in ledger")
    ap.add_argument("--limit", type=int, default=0, help="Max sessions to submit (0 = all)")
    ap.add_argument(
        "--min-turns",
        type=int,
        default=2,
        help="Skip trivial sessions with fewer than N substantive human turns (default: 2)",
    )
    args = ap.parse_args()

    if args.status:
        print(json.dumps(post_json(args.endpoint, {"action": "status"}), indent=2))
        return 0

    files: list[Path] = []
    for raw in args.paths:
        p = Path(raw)
        if p.is_file() and p.suffix == ".jsonl":
            files.append(p)
        elif p.is_dir():
            files.extend(Path(f) for f in glob.glob(str(p / "**" / "*.jsonl"), recursive=True))
    files.sort(key=lambda p: p.stat().st_mtime, reverse=True)

    submitted = 0
    skipped = 0
    for f in files:
        if args.limit > 0 and submitted >= args.limit:
            break
        turns = extract_turns(f)
        if len(turns) < args.min_turns:
            skipped += 1
            continue
        project = infer_project(f)
        session_id = f.stem
        est_bytes = sum(len(t["user"]) + len(t["assistant"]) for t in turns)
        if args.dry_run:
            print(
                f"[dry-run] {project}/{session_id}: {len(turns)} turns, "
                f"{est_bytes/1024:.1f} KB (~{est_bytes//4} tok)"
            )
            submitted += 1
            continue
        try:
            res = post_json(
                args.endpoint,
                {
                    "session_id": session_id,
                    "project": project,
                    "turns": turns,
                    "force": args.force,
                },
            )
            print(f"{project}/{session_id}: {json.dumps(res)}")
            submitted += 1
        except (urllib.error.URLError, OSError) as exc:
            print(f"ERROR {project}/{session_id}: {exc}", file=sys.stderr)
            return 1

    print(f"Done: submitted={submitted} skipped={skipped} total_files={len(files)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
