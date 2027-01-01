#!/usr/bin/env python3
"""v1 API stability contract checker and lockfile generator.

Maintains `docs/gen/v1-surface.lock`, a canonical sorted snapshot of the frozen
/v1 OpenAPI surfaces (`api/openapi-v1.yaml` and `api/openapi-server-v1.yaml`).

Rules:
- Breaking changes (removing an endpoint/method, removing a 2xx response code,
  changing parameter `in`/type, or turning an optional parameter into required)
  FAIL unless the spec declares a version bump.
- Additive changes (new endpoint/method, new optional parameter) require
  regenerating `docs/gen/v1-surface.lock` via `--write` and adding a changelog
  note in `docs/V1_STABILITY.md`.
- Identical surface passes cleanly (`v1-stability-check: ok`).
"""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path
from typing import Any

import yaml

ROOT = Path(__file__).resolve().parents[1]
KB_SPEC = ROOT / "api" / "openapi-v1.yaml"
SERVER_SPEC = ROOT / "api" / "openapi-server-v1.yaml"
LOCKFILE = ROOT / "docs" / "gen" / "v1-surface.lock"

HTTP_METHODS = ("get", "post", "put", "patch", "delete", "head", "options")


def _schema_sig(schema: Any) -> str:
    if not isinstance(schema, dict):
        return ""
    if "$ref" in schema:
        return "$ref:" + str(schema["$ref"]).rsplit("/", 1)[-1]
    t = str(schema.get("type", ""))
    if t == "array":
        return f"array<{_schema_sig(schema.get('items', {}))}>"
    if "enum" in schema and isinstance(schema["enum"], list):
        vals = ",".join(sorted(str(v) for v in schema["enum"]))
        return f"{t or 'enum'}[{vals}]"
    return t


def _extract_body_required(op: dict[str, Any]) -> list[str]:
    rb = op.get("requestBody") or {}
    content = rb.get("content") or {}
    app_json = content.get("application/json") or {}
    schema = app_json.get("schema") or {}
    req = schema.get("required") or []
    return sorted(str(x) for x in req) if isinstance(req, list) else []


def extract_surface(spec: dict[str, Any]) -> dict[str, Any]:
    info = spec.get("info") or {}
    paths = spec.get("paths") or {}
    endpoints: dict[str, dict[str, Any]] = {}

    for path in sorted(paths.keys()):
        item = paths[path] or {}
        path_params = item.get("parameters") or []
        for method in HTTP_METHODS:
            if method not in item:
                continue
            op = item[method] or {}
            key = f"{method.upper()} {path}"
            merged_params: dict[str, dict[str, Any]] = {}
            for p in list(path_params) + list(op.get("parameters") or []):
                if not isinstance(p, dict):
                    continue
                pname = str(p.get("name", ""))
                ploc = str(p.get("in", ""))
                merged_params[f"{ploc}:{pname}"] = {
                    "in": ploc,
                    "name": pname,
                    "required": bool(p.get("required", False)),
                    "type": _schema_sig(p.get("schema") or {}),
                }
            responses = op.get("responses") or {}
            endpoints[key] = {
                "params": [merged_params[k] for k in sorted(merged_params.keys())],
                "request_body_required": bool((op.get("requestBody") or {}).get("required", False)),
                "request_body_required_fields": _extract_body_required(op),
                "response_codes": sorted(str(code) for code in responses.keys()),
            }

    return {
        "api_version": str(info.get("version", "")),
        "endpoint_count": len(endpoints),
        "endpoints": endpoints,
    }


def build_snapshot(kb_spec: dict[str, Any], server_spec: dict[str, Any]) -> dict[str, Any]:
    return {
        "lock_schema_version": 1,
        "stability": "stable",
        "surfaces": {
            "kb_v1": extract_surface(kb_spec),
            "server_v1": extract_surface(server_spec),
        },
    }


def diff_snapshots(locked: dict[str, Any], current: dict[str, Any]) -> tuple[list[str], list[str]]:
    """Return (breaking_changes, additive_or_drift_changes)."""
    breaking: list[str] = []
    additive: list[str] = []

    locked_surfaces = locked.get("surfaces") or {}
    curr_surfaces = current.get("surfaces") or {}

    for sname in sorted(set(locked_surfaces.keys()) | set(curr_surfaces.keys())):
        if sname not in curr_surfaces:
            breaking.append(f"{sname}: entire surface removed")
            continue
        if sname not in locked_surfaces:
            additive.append(f"{sname}: new surface added")
            continue

        ls = locked_surfaces[sname]
        cs = curr_surfaces[sname]
        if ls.get("api_version") != cs.get("api_version"):
            additive.append(
                f"{sname}: api_version changed {ls.get('api_version')!r} -> {cs.get('api_version')!r}"
            )

        l_eps = ls.get("endpoints") or {}
        c_eps = cs.get("endpoints") or {}

        for ep in sorted(l_eps.keys()):
            if ep not in c_eps:
                breaking.append(f"{sname}: endpoint removed: {ep}")
                continue
            le = l_eps[ep]
            ce = c_eps[ep]

            # Response codes: removing any 2xx response is breaking
            l_2xx = {c for c in le.get("response_codes", []) if c.startswith("2")}
            c_2xx = {c for c in ce.get("response_codes", []) if c.startswith("2")}
            for removed_code in sorted(l_2xx - c_2xx):
                breaking.append(f"{sname}: {ep} removed 2xx response {removed_code}")
            if le.get("response_codes") != ce.get("response_codes"):
                additive.append(f"{sname}: {ep} response_codes drifted")

            # Request body requiredness tightening is breaking
            if not le.get("request_body_required") and ce.get("request_body_required"):
                breaking.append(f"{sname}: {ep} requestBody became required")
            l_req_fields = set(le.get("request_body_required_fields", []))
            c_req_fields = set(ce.get("request_body_required_fields", []))
            for new_req in sorted(c_req_fields - l_req_fields):
                breaking.append(f"{sname}: {ep} added required body field {new_req!r}")
            if l_req_fields != c_req_fields:
                additive.append(f"{sname}: {ep} request_body_required_fields drifted")

            # Parameter compatibility
            l_params = {f"{p['in']}:{p['name']}": p for p in le.get("params", [])}
            c_params = {f"{p['in']}:{p['name']}": p for p in ce.get("params", [])}
            for pk, lp in sorted(l_params.items()):
                if pk not in c_params:
                    breaking.append(f"{sname}: {ep} removed parameter {pk}")
                    continue
                cp = c_params[pk]
                if lp.get("type") != cp.get("type"):
                    breaking.append(
                        f"{sname}: {ep} parameter {pk} type changed {lp.get('type')!r} -> {cp.get('type')!r}"
                    )
                if not lp.get("required") and cp.get("required"):
                    breaking.append(f"{sname}: {ep} parameter {pk} became required")
            for pk, cp in sorted(c_params.items()):
                if pk not in l_params:
                    if cp.get("required"):
                        breaking.append(f"{sname}: {ep} added required parameter {pk}")
                    else:
                        additive.append(f"{sname}: {ep} added optional parameter {pk}")

        for ep in sorted(c_eps.keys()):
            if ep not in l_eps:
                additive.append(f"{sname}: endpoint added: {ep}")

    return breaking, additive


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Check or update docs/gen/v1-surface.lock")
    parser.add_argument("--write", action="store_true", help="Regenerate the lockfile")
    parser.add_argument("--lockfile", type=Path, default=LOCKFILE)
    parser.add_argument("--kb-spec", type=Path, default=KB_SPEC)
    parser.add_argument("--server-spec", type=Path, default=SERVER_SPEC)
    args = parser.parse_args(argv)

    kb_spec = yaml.safe_load(args.kb_spec.read_text(encoding="utf-8"))
    server_spec = yaml.safe_load(args.server_spec.read_text(encoding="utf-8"))
    current = build_snapshot(kb_spec, server_spec)
    rendered = json.dumps(current, indent=2, sort_keys=True) + "\n"

    if args.write:
        args.lockfile.parent.mkdir(parents=True, exist_ok=True)
        args.lockfile.write_text(rendered, encoding="utf-8")
        kb_n = current["surfaces"]["kb_v1"]["endpoint_count"]
        srv_n = current["surfaces"]["server_v1"]["endpoint_count"]
        print(
            f"v1-stability-check: wrote {args.lockfile.relative_to(ROOT) if args.lockfile.is_relative_to(ROOT) else args.lockfile} "
            f"(kb_v1={kb_n}, server_v1={srv_n})"
        )
        return 0

    if not args.lockfile.exists():
        print(f"v1-stability-check: FAIL — missing lockfile {args.lockfile}; run with --write", file=sys.stderr)
        return 1

    locked = json.loads(args.lockfile.read_text(encoding="utf-8"))
    breaking, additive = diff_snapshots(locked, current)

    if breaking:
        print("v1-stability-check: FAIL — BREAKING /v1 API changes detected:", file=sys.stderr)
        for item in breaking:
            print(f"  BREAKING: {item}", file=sys.stderr)
        print(
            "Breaking changes require a versioned API bump and changelog entry in docs/V1_STABILITY.md.",
            file=sys.stderr,
        )
        return 1

    if additive or locked != current:
        print(
            "v1-stability-check: FAIL — /v1 surface drifted from docs/gen/v1-surface.lock "
            "(additive changes require regenerating the lockfile and noting docs/V1_STABILITY.md):",
            file=sys.stderr,
        )
        for item in additive:
            print(f"  DRIFT: {item}", file=sys.stderr)
        return 1

    kb_n = current["surfaces"]["kb_v1"]["endpoint_count"]
    srv_n = current["surfaces"]["server_v1"]["endpoint_count"]
    print(f"v1-stability-check: ok (kb_v1={kb_n}, server_v1={srv_n}, lockfile matches)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
