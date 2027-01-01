#!/usr/bin/env python3
"""Config authority surface checker.

Verifies:
1. `docs/config-env-allowlist.json` is well-formed, unique, and carries
   non-empty rationale + owner for every retained env-only exception and
   documents the `require_session_worktree` authority precedence.
2. `src/server/server_main.c` passes a configured TTL (never hardcoded `-1`)
   to `kb_cache_configure(...)`.
3. Inventories all `getenv("AIMEE_*")` and `os.Getenv("AIMEE_*")` references
   across `src/` and `server-go/` so coverage spans C, Go, and CLI axes.
"""

from __future__ import annotations

import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
ALLOWLIST = ROOT / "docs" / "config-env-allowlist.json"
SERVER_MAIN = ROOT / "src" / "server" / "server_main.c"

C_ENV_RE = re.compile(r'\bgetenv\s*\(\s*"(AIMEE_[A-Z0-9_]+)"\s*\)')
GO_ENV_RE = re.compile(r'\bos\.(?:Getenv|LookupEnv)\s*\(\s*"(AIMEE_[A-Z0-9_]+)"\s*\)')


def validate_allowlist(data: dict) -> list[str]:
    errs: list[str] = []
    if data.get("schema_version") != 1:
        errs.append("schema_version must be 1")
    prec = data.get("worktree_authority_precedence")
    if not isinstance(prec, dict) or prec.get("config_key") != "require_session_worktree":
        errs.append("worktree_authority_precedence must define config_key=require_session_worktree")
    seen = set()
    entries = data.get("env_only_exceptions")
    if not isinstance(entries, list) or not entries:
        errs.append("env_only_exceptions must be a non-empty list")
        return errs
    for e in entries:
        name = str(e.get("name", "")).strip()
        if not name:
            errs.append("empty env_only_exceptions entry name")
            continue
        if name in seen:
            errs.append(f"duplicate env_only_exceptions entry: {name}")
        seen.add(name)
        if not str(e.get("owner", "")).strip():
            errs.append(f"{name}: missing owner")
        if not str(e.get("rationale", "")).strip():
            errs.append(f"{name}: missing rationale")
        if not str(e.get("category", "")).strip():
            errs.append(f"{name}: missing category")
    return errs


def scan_env_inventory(root: Path) -> tuple[set[str], set[str]]:
    c_vars: set[str] = set()
    go_vars: set[str] = set()
    src_dir = root / "src"
    if src_dir.is_dir():
        for p in src_dir.rglob("*.c"):
            if "tests" in p.parts or "vendor" in p.parts or "build" in p.parts:
                continue
            c_vars.update(C_ENV_RE.findall(p.read_text(encoding="utf-8", errors="ignore")))
    go_dir = root / "server-go"
    if go_dir.is_dir():
        for p in go_dir.rglob("*.go"):
            if p.name.endswith("_test.go"):
                continue
            go_vars.update(GO_ENV_RE.findall(p.read_text(encoding="utf-8", errors="ignore")))
    return c_vars, go_vars


def check_kb_cache_configured(server_main: Path) -> list[str]:
    text = server_main.read_text(encoding="utf-8")
    if re.search(r'\bkb_cache_configure\s*\(\s*-1\s*\)', text):
        return ["src/server/server_main.c must pass configured kb_cache_ttl_s instead of hardcoded kb_cache_configure(-1)"]
    return []


def main() -> int:
    data = json.loads(ALLOWLIST.read_text(encoding="utf-8"))
    errs = validate_allowlist(data)
    errs.extend(check_kb_cache_configured(SERVER_MAIN))
    c_vars, go_vars = scan_env_inventory(ROOT)
    if errs:
        for e in errs:
            print(f"config-authority-surface-check: FAIL — {e}", file=sys.stderr)
        return 1
    print(
        f"config-authority-surface-check: ok (allowlist={len(data['env_only_exceptions'])}, "
        f"inventoried C={len(c_vars)} Go={len(go_vars)})"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
