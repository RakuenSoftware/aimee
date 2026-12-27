#!/usr/bin/env python3
"""Split or compose server-go/modules/aimee/operations.json from per-family specs.

The monolithic 30k-line operations.json remains the single runtime/build wire
catalog consumed by Go and C contract checks, while per-family fragments under
server-go/modules/aimee/operations/ provide small, reviewable domain files.

Usage:
  python3 scripts/gen-operations-catalog.py --split   # split operations.json -> operations/
  python3 scripts/gen-operations-catalog.py           # compose operations/ -> operations.json
  python3 scripts/gen-operations-catalog.py --check   # verify operations.json matches operations/
"""
from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
CATALOG_PATH = ROOT / "server-go" / "modules" / "aimee" / "operations.json"
FRAG_DIR = ROOT / "server-go" / "modules" / "aimee" / "operations"
META_PATH = FRAG_DIR / "meta.json"


def split_catalog() -> int:
    doc = json.loads(CATALOG_PATH.read_text(encoding="utf-8"))
    FRAG_DIR.mkdir(parents=True, exist_ok=True)
    family_order = [f["name"] for f in doc["families"]]
    meta = {k: v for k, v in doc.items() if k != "operations"}
    meta["family_order"] = family_order
    meta["operation_order"] = [[op["family"], op["name"]] for op in doc["operations"]]
    META_PATH.write_text(json.dumps(meta, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")

    by_family: dict[str, list[dict]] = {name: [] for name in family_order}
    for op in doc["operations"]:
        fam = op["family"]
        if fam not in by_family:
            by_family[fam] = []
        by_family[fam].append(op)

    for fam, ops in by_family.items():
        out = FRAG_DIR / f"{fam}.json"
        out.write_text(json.dumps({"family": fam, "operations": ops}, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    print(f"gen-operations-catalog: split {len(doc['operations'])} ops across {len(by_family)} family files")
    return 0


def compose_catalog() -> dict:
    meta = json.loads(META_PATH.read_text(encoding="utf-8"))
    family_order = meta.pop("family_order")
    op_order = meta.pop("operation_order", None)
    by_key: dict[tuple[str, str], dict] = {}
    ordered_default: list[dict] = []
    for fam in family_order:
        frag = json.loads((FRAG_DIR / f"{fam}.json").read_text(encoding="utf-8"))
        if frag.get("family") != fam:
            raise ValueError(f"{fam}.json declares family={frag.get('family')!r}")
        for op in frag["operations"]:
            by_key[(op["family"], op["name"])] = op
            ordered_default.append(op)
    if op_order is not None:
        ops = [by_key[(f, n)] for f, n in op_order]
        seen = {(f, n) for f, n in op_order}
        for op in ordered_default:
            if (op["family"], op["name"]) not in seen:
                ops.append(op)
    else:
        ops = ordered_default
    doc = dict(meta)
    doc["operations"] = ops
    return doc


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--split", action="store_true")
    ap.add_argument("--check", action="store_true")
    args = ap.parse_args()

    if args.split:
        return split_catalog()

    composed = compose_catalog()
    if args.check:
        current = json.loads(CATALOG_PATH.read_text(encoding="utf-8"))
        if current != composed:
            print("gen-operations-catalog: operations.json is out of sync with operations/*.json", file=sys.stderr)
            return 1
        print(f"gen-operations-catalog: ok ({len(composed['operations'])} operations across {len(composed['families'])} families)")
        return 0

    CATALOG_PATH.write_text(json.dumps(composed, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    print(f"gen-operations-catalog: wrote {CATALOG_PATH} ({len(composed['operations'])} operations)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
