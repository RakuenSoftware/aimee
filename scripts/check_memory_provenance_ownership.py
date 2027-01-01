#!/usr/bin/env python3
"""Guardrail: canonical provenance-tier rendering & policy belong only in server-go/modules/governance."""

from __future__ import annotations

import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OWNER = ROOT / "server-go" / "modules" / "governance" / "provenance_tiers.go"
FORBIDDEN_TOKEN = "<untrusted_evidence "


def main() -> int:
    if not OWNER.exists():
        print("check_memory_provenance_ownership: FAIL — missing server-go/modules/governance/provenance_tiers.go", file=sys.stderr)
        return 1
    violations: list[str] = []
    for base in (ROOT / "src", ROOT / "server-go"):
        for p in base.rglob("*"):
            if not p.is_file() or p.suffix not in (".c", ".h", ".go"):
                continue
            if "tests" in p.parts or p.name.endswith("_test.go") or "vendor" in p.parts:
                continue
            if p.resolve() == OWNER.resolve():
                continue
            if FORBIDDEN_TOKEN in p.read_text(encoding="utf-8", errors="ignore"):
                violations.append(str(p.relative_to(ROOT)))
    if violations:
        print("check_memory_provenance_ownership: FAIL — Tier-3 renderer found outside server-go/modules/governance:", file=sys.stderr)
        for v in violations:
            print(f"  {v}", file=sys.stderr)
        return 1
    print("check_memory_provenance_ownership: ok (canonical provenance policy owned by server-go/modules/governance)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
