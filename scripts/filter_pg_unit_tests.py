#!/usr/bin/env python3
"""Filter TEST_TARGETS for AIMEE_TEST_PG=1 so unit-tests-pg runs only DB-linked tests.

Pure in-memory C tests (HTTP parsers, CLI argspec, delegate drivers, crypto, etc.)
never touch PostgreSQL or the sqlite-shim; they already run under ASan+UBSan in
the primary unit-tests shards. Running them a second time under unit-tests-pg
wastes ~65% of the PG lane's compile, link, and execution time.
"""

from __future__ import annotations

import os
import re
import sys
from pathlib import Path

DB_TOKENS = (
    "KB_STORE_TEST_BACKEND",
    "TEST_CORE_OBJS",
    "TEST_DATA_OBJS",
    "TEST_POSTGRES",
    "db_postgres",
    "kb_store",
    "PQ_LIB",
    "libpq",
    "sqlite",
    "store_module_fixture",
    "AIMEE_TEST_PG",
    "AIMEE_STORE_URL",
)

RULE_RE = re.compile(
    r"^\$\(TESTPREFIX\)/(unit-test-[A-Za-z0-9_-]+):(.*?)(?=\n(?:\$\(TESTPREFIX\)/|[A-Za-z0-9_.-]+\s*[:=])|\Z)",
    re.M | re.S,
)


def pg_relevant_targets(rules_text: str, targets: list[str]) -> list[str]:
    db_names: set[str] = set()
    for match in RULE_RE.finditer(rules_text):
        name, body = match.group(1), match.group(2)
        if name.endswith("-pg") or any(tok in body for tok in DB_TOKENS):
            db_names.add(name)
    out: list[str] = []
    for target in targets:
        base = os.path.basename(target)
        if base in db_names or base.endswith("-pg"):
            out.append(target)
    return out


def shard_targets(targets: list[str], count: int, shard: int) -> list[str]:
    if count <= 1:
        return targets
    if shard < 0 or shard >= count:
        return []
    return [t for idx, t in enumerate(targets) if idx % count == shard]


def main(argv: list[str]) -> int:
    if len(argv) < 4:
        print(
            "usage: filter_pg_unit_tests.py <Rules.mk> <shard_count> <shard_index> [targets...]",
            file=sys.stderr,
        )
        return 2
    rules_path = Path(argv[1])
    count = int(argv[2])
    shard = int(argv[3])
    targets = argv[4:]
    selected = shard_targets(pg_relevant_targets(rules_path.read_text(), targets), count, shard)
    print(" ".join(selected))
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
