#!/usr/bin/env python3
"""Verify suite-wide feature-liveness inventory completeness, evidence, and expiry."""

from __future__ import annotations

import argparse
from datetime import date
import json
from pathlib import Path
import re
import sys
from typing import Any


LEDGER_REL = "docs/audit/feature-liveness-inventory.json"
VALID_DISPOSITIONS = {
    "retain/move",
    "consolidate",
    "replace-then-delete",
    "delete",
    "unknown",
}
VALID_EVIDENCE_KINDS = {
    "user_journey",
    "operator_journey",
    "production_consumer",
}
FORBIDDEN_EVIDENCE_KINDS = {
    "self_registration",
    "self_scheduling",
    "config_exposure",
    "schema_exposure",
    "test_only",
}
EXPIRING_DISPOSITIONS = {"replace-then-delete", "delete", "unknown"}
ISO_DATE_RE = re.compile(r"^\d{4}-\d{2}-\d{2}$")


class CheckError(ValueError):
    pass


def require(condition: bool, rule: str, detail: str) -> None:
    if not condition:
        raise CheckError(f"rule={rule}: {detail}")


def _parse_canonical_modules(root: Path) -> list[str]:
    path = root / "tests/baselines/modules/canonical-inventory.yaml"
    if not path.is_file():
        return []
    modules: list[str] = []
    for line in path.read_text(encoding="utf-8").splitlines():
        m = re.match(r"^\s*-\s+id:\s*([a-zA-Z0-9_-]+)\s*$", line)
        if m:
            modules.append(m.group(1))
    return sorted(set(modules))


def _parse_config_operations(root: Path) -> list[str]:
    path = root / "src/modules/config/eventcontract/operations.json"
    if not path.is_file():
        return []
    data = json.loads(path.read_text(encoding="utf-8"))
    ops = data.get("operations", data) if isinstance(data, dict) else data
    names: list[str] = []
    if isinstance(ops, list):
        for item in ops:
            if isinstance(item, dict) and item.get("name"):
                names.append(str(item["name"]))
            elif isinstance(item, str):
                names.append(item)
    elif isinstance(ops, dict):
        names.extend(str(k) for k in ops.keys())
    return sorted(set(names))


def discover_clusters(root: Path) -> dict[str, dict[str, Any]]:
    """Mechanically discover every production feature cluster in the repository."""
    clusters: dict[str, dict[str, Any]] = {}

    go_modules_dir = root / "server-go/modules"
    if go_modules_dir.is_dir():
        for entry in sorted(go_modules_dir.iterdir()):
            if entry.is_dir() and not entry.name.startswith("."):
                clusters[f"go-module:{entry.name}"] = {
                    "surface": "server-go/modules",
                    "path": f"server-go/modules/{entry.name}",
                }

    go_internal_dir = root / "server-go/internal"
    if go_internal_dir.is_dir():
        for entry in sorted(go_internal_dir.iterdir()):
            if entry.is_dir() and not entry.name.startswith("."):
                clusters[f"go-internal:{entry.name}"] = {
                    "surface": "server-go/internal",
                    "path": f"server-go/internal/{entry.name}",
                }

    for web_dir in ("runtime-web", "control-web", "frontend"):
        if (root / web_dir).is_dir():
            clusters[f"web:{web_dir}"] = {
                "surface": "web",
                "path": web_dir,
            }

    c_modules_dir = root / "src/modules"
    if c_modules_dir.is_dir():
        for entry in sorted(c_modules_dir.iterdir()):
            if entry.is_dir() and not entry.name.startswith("."):
                clusters[f"c-module:{entry.name}"] = {
                    "surface": "src/modules",
                    "path": f"src/modules/{entry.name}",
                }

    c_core_dir = root / "src/core"
    if c_core_dir.is_dir():
        for entry in sorted(c_core_dir.iterdir()):
            if entry.is_dir() and entry.name != "cmake" and not entry.name.startswith("."):
                clusters[f"c-core:{entry.name}"] = {
                    "surface": "src/core",
                    "path": f"src/core/{entry.name}",
                }

    if (root / "src/server").is_dir():
        clusters["c-host:server"] = {"surface": "src/server", "path": "src/server"}
    if (root / "src/kb").is_dir():
        clusters["c-host:kb"] = {"surface": "src/kb", "path": "src/kb"}
    if list((root / "src").glob("cli_*.c")):
        clusters["c-host:cli"] = {"surface": "src/cli", "path": "src/cli_*.c"}

    route_desc = root / "docs/gen/v1-route-descriptor.json"
    if route_desc.is_file():
        payload = json.loads(route_desc.read_text(encoding="utf-8"))
        routes = payload.get("routes", payload) if isinstance(payload, dict) else payload
        prefixes: set[str] = set()
        for row in routes:
            if not isinstance(row, dict):
                continue
            rpath = str(row.get("path", ""))
            if rpath.startswith("/v1/"):
                parts = rpath.split("/")
                if len(parts) > 2 and parts[2]:
                    prefixes.add(parts[2])
        for prefix in sorted(prefixes):
            clusters[f"route:{prefix}"] = {
                "surface": "v1-routes",
                "path": f"/v1/{prefix}",
            }

    for mod_id in _parse_canonical_modules(root):
        clusters[f"inventory-module:{mod_id}"] = {
            "surface": "canonical-inventory",
            "path": "tests/baselines/modules/canonical-inventory.yaml",
        }

    for op_name in _parse_config_operations(root):
        clusters[f"config-op:{op_name}"] = {
            "surface": "config-contract",
            "path": "src/modules/config/eventcontract/operations.json",
        }

    return clusters


def validate_ledger(root: Path, *, today: date | None = None, ledger_path: Path | None = None) -> dict[str, int]:
    check_date = today or date.today()
    discovered = discover_clusters(root)
    require(bool(discovered), "discovery", "mechanical cluster discovery returned zero clusters")

    path = ledger_path or (root / LEDGER_REL)
    require(path.is_file(), "ledger-missing", f"feature-liveness ledger not found: {path}")
    try:
        ledger = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        raise CheckError(f"rule=ledger-json: cannot parse {path}: {exc}") from exc

    require(isinstance(ledger, dict), "ledger-schema", "ledger root must be a JSON object")
    require(ledger.get("schema_version") == 1, "ledger-schema", "schema_version must be 1")
    entries = ledger.get("clusters")
    require(isinstance(entries, list) and len(entries) > 0, "ledger-schema", "clusters must be a non-empty list")

    recorded: dict[str, dict[str, Any]] = {}
    for idx, entry in enumerate(entries):
        require(isinstance(entry, dict), "entry-schema", f"clusters[{idx}] must be an object")
        cid = entry.get("id")
        require(isinstance(cid, str) and cid.strip() != "", "entry-id", f"clusters[{idx}] missing id")
        require(cid not in recorded, "duplicate-cluster", f"duplicate cluster id: {cid}")
        recorded[cid] = entry

        disposition = entry.get("disposition")
        require(
            disposition in VALID_DISPOSITIONS,
            "invalid-disposition",
            f"{cid}: invalid disposition {disposition!r}",
        )
        owner = entry.get("owner")
        require(isinstance(owner, str) and owner.strip() != "", "missing-owner", f"{cid}: owner is required")

        if disposition in {"retain/move", "consolidate"}:
            ev_kind = entry.get("evidence_kind")
            require(
                ev_kind not in FORBIDDEN_EVIDENCE_KINDS,
                "excluded-liveness-evidence",
                f"{cid}: evidence_kind {ev_kind!r} is excluded from liveness proof",
            )
            require(
                ev_kind in VALID_EVIDENCE_KINDS,
                "missing-evidence-kind",
                f"{cid}: evidence_kind must be one of {sorted(VALID_EVIDENCE_KINDS)}, got {ev_kind!r}",
            )
            journey = entry.get("consumer_or_journey")
            require(
                isinstance(journey, str) and len(journey.strip()) >= 8,
                "missing-liveness-evidence",
                f"{cid}: retain/move and consolidate entries require non-self consumer_or_journey evidence",
            )

        if disposition in EXPIRING_DISPOSITIONS:
            touch_set = entry.get("touch_set")
            require(
                isinstance(touch_set, list) and len(touch_set) > 0 and all(isinstance(t, str) and t.strip() for t in touch_set),
                "missing-touch-set",
                f"{cid}: {disposition} requires non-empty touch_set",
            )
            for req_field in ("compatibility_impact", "rollback_owner", "reviewer"):
                val = entry.get(req_field)
                require(
                    isinstance(val, str) and val.strip() != "",
                    f"missing-{req_field}",
                    f"{cid}: {disposition} requires {req_field}",
                )
            expires_raw = entry.get("expires_on")
            require(
                isinstance(expires_raw, str) and bool(ISO_DATE_RE.fullmatch(expires_raw)),
                "missing-expiry",
                f"{cid}: {disposition} requires ISO-8601 expires_on (YYYY-MM-DD)",
            )
            try:
                expires_date = date.fromisoformat(expires_raw)
            except ValueError as exc:
                raise CheckError(f"rule=invalid-expiry: {cid}: {exc}") from exc
            require(
                expires_date >= check_date,
                "expired-disposition",
                f"{cid}: {disposition} expired on {expires_raw} (checked against {check_date.isoformat()})",
            )

    missing = sorted(set(discovered) - set(recorded))
    require(
        not missing,
        "unclassified-clusters",
        f"fresh discovery found {len(missing)} unclassified cluster(s): {', '.join(missing[:10])}",
    )
    orphans = sorted(set(recorded) - set(discovered))
    require(
        not orphans,
        "orphan-clusters",
        f"ledger contains {len(orphans)} retired/missing cluster(s): {', '.join(orphans[:10])}",
    )

    counts: dict[str, int] = {d: 0 for d in sorted(VALID_DISPOSITIONS)}
    for entry in entries:
        counts[entry["disposition"]] += 1
    counts["total"] = len(entries)
    return counts


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Validate suite-wide feature-liveness inventory.")
    parser.add_argument("--config-root", type=Path, default=Path(__file__).resolve().parents[1])
    parser.add_argument("--ledger", type=Path, default=None)
    parser.add_argument("--today", default=None, help="Override ISO date (YYYY-MM-DD) for expiry checks.")
    args = parser.parse_args(argv)

    check_date = date.fromisoformat(args.today) if args.today else date.today()
    try:
        counts = validate_ledger(args.config_root.resolve(), today=check_date, ledger_path=args.ledger)
    except (CheckError, ValueError) as exc:
        print(f"feature-liveness-inventory: ERROR {exc}", file=sys.stderr)
        return 1
    print(
        "feature-liveness-inventory: ok "
        f"(total={counts['total']} retain/move={counts['retain/move']} "
        f"consolidate={counts['consolidate']} replace-then-delete={counts['replace-then-delete']} "
        f"delete={counts['delete']} unknown={counts['unknown']})"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
