#!/usr/bin/env python3
"""Verify advertised MCP tool schemas against the portable JSON Schema dialect
and multiple regex/schema engines.

Reads a JSON payload with either {"tools": [...]} or a top-level list of MCP
tool descriptors (from a file path or stdin) and checks:
  - Tool name grammar and description length (<= 4096 chars)
  - Per-tool inputSchema serialized byte budget (<= 5,000 bytes)
  - Schema nesting depth (<= 10)
  - Plain root object (no root anyOf/oneOf/allOf)
  - Portable keyword allowlist (no oneOf, $schema, dependentRequired,
    dependencies, title, examples, propertyNames, format)
  - No type lists (use anyOf with typed branches instead)
  - Every array node defines items
  - Portable ASCII anchored regex patterns compiled across Python re and,
    when available, google-re2, jsonschema-rs, and Node V8 RegExp.
"""

from __future__ import annotations

import argparse
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
from typing import Any

TOOL_NAME_RE = re.compile(r"^[a-zA-Z][a-zA-Z0-9_:-]{0,63}$")
MAX_DESCRIPTION_CHARS = 4096
MAX_INPUT_SCHEMA_BYTES = 5000
MAX_SCHEMA_DEPTH = 10

FORBIDDEN_KEYWORDS = {
    "oneOf",
    "$schema",
    "dependentRequired",
    "dependencies",
    "title",
    "examples",
    "propertyNames",
    "format",
}


def schema_depth(node: Any) -> int:
    if isinstance(node, dict):
        if not node:
            return 1
        return 1 + max(schema_depth(v) for v in node.values())
    if isinstance(node, list):
        if not node:
            return 1
        return 1 + max(schema_depth(v) for v in node)
    return 0


def check_portable_pattern(pattern: str) -> list[str]:
    issues: list[str] = []
    if not pattern.startswith("^") or not pattern.endswith("$"):
        issues.append("pattern must be anchored with ^...$")
    if any(ord(ch) < 0x20 or ord(ch) > 0x7E for ch in pattern):
        issues.append("pattern contains non-ASCII character")
    try:
        re.compile(pattern)
    except re.error as exc:
        issues.append(f"python re compile failed: {exc}")
    return issues


def validate_node(
    tool_name: str,
    node: Any,
    path: str,
    is_root: bool,
    violations: list[dict[str, str]],
    patterns: list[tuple[str, str]],
) -> None:
    if not isinstance(node, dict):
        return

    for kw in FORBIDDEN_KEYWORDS:
        if kw in node:
            violations.append(
                {
                    "tool": tool_name,
                    "path": path,
                    "rule": "forbidden-keyword",
                    "detail": f"keyword {kw!r} is outside the portable advertised dialect",
                }
            )

    if is_root:
        if node.get("type") != "object":
            violations.append(
                {
                    "tool": tool_name,
                    "path": path,
                    "rule": "root-shape",
                    "detail": f"root inputSchema must have type='object' (got {node.get('type')!r})",
                }
            )
        for comb in ("anyOf", "oneOf", "allOf"):
            if comb in node:
                violations.append(
                    {
                        "tool": tool_name,
                        "path": path,
                        "rule": "root-combinator",
                        "detail": f"root inputSchema must not contain {comb!r}",
                    }
                )

    tval = node.get("type")
    if isinstance(tval, list):
        violations.append(
            {
                "tool": tool_name,
                "path": path,
                "rule": "type-list",
                "detail": "type lists are rejected by strict gateways; use anyOf branches",
            }
        )
    if tval == "array" and "items" not in node:
        violations.append(
            {
                "tool": tool_name,
                "path": path,
                "rule": "array-items",
                "detail": "array schema must declare items",
            }
        )

    pat = node.get("pattern")
    if isinstance(pat, str):
        patterns.append((f"{tool_name}:{path}", pat))
        for issue in check_portable_pattern(pat):
            violations.append(
                {
                    "tool": tool_name,
                    "path": path,
                    "rule": "pattern",
                    "detail": issue,
                }
            )

    props = node.get("properties")
    if isinstance(props, dict):
        for k, v in props.items():
            validate_node(tool_name, v, f"{path}.properties.{k}", False, violations, patterns)

    items = node.get("items")
    if isinstance(items, dict):
        validate_node(tool_name, items, f"{path}.items", False, violations, patterns)

    for comb in ("anyOf", "allOf"):
        branches = node.get(comb)
        if isinstance(branches, list):
            for idx, branch in enumerate(branches):
                validate_node(tool_name, branch, f"{path}.{comb}[{idx}]", False, violations, patterns)


def check_extra_engines(patterns: list[tuple[str, str]], schemas: list[tuple[str, dict[str, Any]]]) -> list[dict[str, Any]]:
    results: list[dict[str, Any]] = []
    # Optional google-re2
    try:
        import re2  # type: ignore

        failures = []
        for site, pat in patterns:
            try:
                re2.compile(pat, re2.Options())
            except Exception as exc:
                failures.append({"site": site, "error": str(exc)})
        results.append({"engine": "re2", "available": True, "failures": failures})
    except ImportError:
        results.append({"engine": "re2", "available": False, "failures": []})

    # Optional jsonschema-rs
    try:
        import jsonschema_rs  # type: ignore

        failures = []
        for name, schema in schemas:
            try:
                jsonschema_rs.validator_for(schema)
            except Exception as exc:
                failures.append({"site": name, "error": str(exc)})
        results.append({"engine": "jsonschema-rs", "available": True, "failures": failures})
    except ImportError:
        results.append({"engine": "jsonschema-rs", "available": False, "failures": []})

    # Optional Node V8 RegExp check
    node_bin = shutil.which("node")
    if node_bin and patterns:
        script = (
            "const pats = JSON.parse(require('fs').readFileSync(0,'utf8'));"
            "const out = [];"
            "for (const [site, pat] of pats) {"
            "  for (const f of ['', 'u', 'v']) {"
            "    try { new RegExp(pat, f); } catch (e) { out.push({site, flags: f, error: String(e)}); }"
            "  }"
            "}"
            "process.stdout.write(JSON.stringify(out));"
        )
        proc = subprocess.run(
            [node_bin, "-e", script],
            input=json.dumps(patterns),
            text=True,
            capture_output=True,
            timeout=30,
        )
        if proc.returncode == 0:
            results.append({"engine": "v8", "available": True, "failures": json.loads(proc.stdout or "[]")})
        else:
            results.append({"engine": "v8", "available": True, "failures": [{"site": "<runner>", "error": proc.stderr.strip()}]})
    else:
        results.append({"engine": "v8", "available": bool(node_bin), "failures": []})

    return results


def validate_catalog(tools: list[dict[str, Any]], max_bytes: int = MAX_INPUT_SCHEMA_BYTES, max_depth: int = MAX_SCHEMA_DEPTH) -> dict[str, Any]:
    violations: list[dict[str, str]] = []
    patterns: list[tuple[str, str]] = []
    schemas: list[tuple[str, dict[str, Any]]] = []
    total_bytes = 0
    max_observed_bytes = 0

    for idx, tool in enumerate(tools):
        if not isinstance(tool, dict):
            violations.append({"tool": f"#{idx}", "path": "$", "rule": "tool-object", "detail": "tool entry must be an object"})
            continue
        name = tool.get("name", "")
        if not isinstance(name, str) or not TOOL_NAME_RE.fullmatch(name):
            violations.append({"tool": str(name), "path": "$.name", "rule": "tool-name", "detail": f"invalid tool name {name!r}"})
            name = f"#{idx}"
        desc = tool.get("description", "")
        if isinstance(desc, str) and len(desc) > MAX_DESCRIPTION_CHARS:
            violations.append({"tool": name, "path": "$.description", "rule": "description-length", "detail": f"description exceeds {MAX_DESCRIPTION_CHARS} chars ({len(desc)})"})

        schema = tool.get("inputSchema")
        if not isinstance(schema, dict):
            violations.append({"tool": name, "path": "$.inputSchema", "rule": "missing-schema", "detail": "inputSchema must be an object"})
            continue
        schemas.append((name, schema))
        encoded = json.dumps(schema, separators=(",", ":")).encode("utf-8")
        total_bytes += len(encoded)
        if len(encoded) > max_observed_bytes:
            max_observed_bytes = len(encoded)
        if len(encoded) > max_bytes:
            violations.append({"tool": name, "path": "$.inputSchema", "rule": "input-bytes", "detail": f"serialized inputSchema is {len(encoded)} bytes (> {max_bytes})"})
        depth = schema_depth(schema)
        if depth > max_depth:
            violations.append({"tool": name, "path": "$.inputSchema", "rule": "input-depth", "detail": f"inputSchema nesting depth is {depth} (> {max_depth})"})

        validate_node(name, schema, "$.inputSchema", True, violations, patterns)

    engines = check_extra_engines(patterns, schemas)
    for eng in engines:
        for fail in eng["failures"]:
            violations.append({"tool": fail.get("site", "<engine>"), "path": "$", "rule": f"engine:{eng['engine']}", "detail": fail.get("error", "")})

    return {
        "ok": len(violations) == 0,
        "tool_count": len(tools),
        "total_input_schema_bytes": total_bytes,
        "max_input_schema_bytes": max_observed_bytes,
        "pattern_count": len(patterns),
        "engines": engines,
        "violations": violations,
    }


def main() -> int:
    parser = argparse.ArgumentParser(description="Verify advertised MCP tool schemas against the portable dialect.")
    parser.add_argument("input", nargs="?", help="Path to tools/list JSON file (reads stdin if omitted)")
    parser.add_argument("--json", action="store_true", help="Emit JSON report")
    parser.add_argument("--max-bytes", type=int, default=MAX_INPUT_SCHEMA_BYTES)
    parser.add_argument("--max-depth", type=int, default=MAX_SCHEMA_DEPTH)
    args = parser.parse_args()

    raw = Path(args.input).read_text(encoding="utf-8") if args.input else sys.stdin.read()
    payload = json.loads(raw)
    if isinstance(payload, dict) and isinstance(payload.get("tools"), list):
        tools = payload["tools"]
    elif isinstance(payload, dict) and isinstance(payload.get("result"), dict) and isinstance(payload["result"].get("tools"), list):
        tools = payload["result"]["tools"]
    elif isinstance(payload, list):
        tools = payload
    else:
        print("verify_advertised_mcp_schemas: input must be a tools list or {tools:[...]}", file=sys.stderr)
        return 2

    report = validate_catalog(tools, max_bytes=args.max_bytes, max_depth=args.max_depth)
    if args.json:
        print(json.dumps(report, indent=2))
    else:
        if report["ok"]:
            print(f"verify_advertised_mcp_schemas: ok ({report['tool_count']} tools, {report['total_input_schema_bytes']} schema bytes, max {report['max_input_schema_bytes']} bytes)")
        else:
            print(f"verify_advertised_mcp_schemas: failed ({len(report['violations'])} violations)", file=sys.stderr)
            for v in report["violations"]:
                print(f"  {v['tool']} {v['path']} [{v['rule']}]: {v['detail']}", file=sys.stderr)
    return 0 if report["ok"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
