#!/usr/bin/env python3
"""Static epistemic guard: flags silent completeness defaults (e.g. defaulting
complete/exhaustive flags to true) in retrieval, comparison, coverage, and
reverse-engineering source files.

Missing observation coverage must remain explicit ("unknown" or "partial"),
never silently defaulted to complete/true.
"""

from __future__ import annotations

import argparse
from pathlib import Path
import re
import sys

TARGET_DIRS = (
    "server-go/modules/reverse-engineering",
    "server-go/modules/benchmarks",
    "server-go/modules/economizer",
)

COMPLETE_DEFAULT_RE = re.compile(
    r"\b(?:complete|exhaustive|isComplete|is_complete)\s*(?::?=|\?\?)\s*true\b",
    re.IGNORECASE,
)
EXEMPT_MARKER = "epistemic-default-ok:"


def scan_text(path: str, text: str) -> list[dict[str, object]]:
    findings: list[dict[str, object]] = []
    for lineno, line in enumerate(text.splitlines(), start=1):
        stripped = line.strip()
        if stripped.startswith("//") or stripped.startswith("#") or stripped.startswith("/*"):
            continue
        if EXEMPT_MARKER in line:
            continue
        if COMPLETE_DEFAULT_RE.search(line):
            findings.append(
                {
                    "path": path,
                    "line": lineno,
                    "text": stripped,
                    "rule": "completeness-default-true",
                }
            )
    return findings


def scan_paths(root: Path, dirs: tuple[str, ...] = TARGET_DIRS) -> list[dict[str, object]]:
    findings: list[dict[str, object]] = []
    for rel in dirs:
        base = root / rel
        if not base.exists():
            continue
        for file in sorted(base.rglob("*")):
            if not file.is_file():
                continue
            if file.suffix not in {".go", ".c", ".h", ".py", ".ts"}:
                continue
            if file.name.endswith("_test.go") or file.name.startswith("test_"):
                continue
            findings.extend(
                scan_text(str(file.relative_to(root)), file.read_text(encoding="utf-8", errors="ignore"))
            )
    return findings


def main() -> int:
    parser = argparse.ArgumentParser(description="Check for silent completeness=true defaults.")
    parser.add_argument("paths", nargs="*", help="Optional relative directories to scan")
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[1]
    dirs = tuple(args.paths) if args.paths else TARGET_DIRS
    findings = scan_paths(root, dirs)
    if findings:
        print(f"check_epistemic_defaults: failed ({len(findings)} finding(s))", file=sys.stderr)
        for f in findings:
            print(f"  {f['path']}:{f['line']} [{f['rule']}]: {f['text']}", file=sys.stderr)
        return 1
    print(f"check_epistemic_defaults: ok ({len(dirs)} target tree(s) scanned)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
