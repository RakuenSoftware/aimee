#!/usr/bin/env python3
"""Live MCP stdio doctor: verifies initialize, tools/list catalog digest and
size, portable JSON Schema dialect compliance, and an optional target-free
probe tool call against an actual MCP stdio adapter."""

from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import shlex
import subprocess
import sys
import time
from typing import Any

sys.path.insert(0, str(Path(__file__).resolve().parent))
import verify_advertised_mcp_schemas as schema_check  # noqa: E402


def _send(proc: subprocess.Popen[str], obj: dict[str, Any]) -> None:
    assert proc.stdin is not None
    proc.stdin.write(json.dumps(obj, separators=(",", ":")) + "\n")
    proc.stdin.flush()


def _recv_id(proc: subprocess.Popen[str], expected_id: int, timeout: float) -> dict[str, Any]:
    assert proc.stdout is not None
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        line = proc.stdout.readline()
        if not line:
            raise RuntimeError("MCP server closed stdout before replying")
        line = line.strip()
        if not line:
            continue
        msg = json.loads(line)
        if msg.get("id") == expected_id:
            return msg
    raise TimeoutError(f"timed out waiting for JSON-RPC id={expected_id}")


def run_doctor(
    command: list[str],
    *,
    timeout: float = 15.0,
    probe_tool: str | None = None,
    probe_args: dict[str, Any] | None = None,
) -> dict[str, Any]:
    checks: list[dict[str, Any]] = []
    started = time.monotonic()
    proc = subprocess.Popen(
        command,
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    server_info: dict[str, Any] = {}
    catalog_digest = ""
    schema_report: dict[str, Any] = {}
    tools_list_bytes = 0
    tool_names: list[str] = []

    try:
        # 1. Initialize handshake
        _send(
            proc,
            {
                "jsonrpc": "2.0",
                "id": 1,
                "method": "initialize",
                "params": {
                    "protocolVersion": "2024-11-05",
                    "capabilities": {},
                    "clientInfo": {"name": "aimee-mcp-doctor", "version": "1"},
                },
            },
        )
        init_resp = _recv_id(proc, 1, timeout)
        if "error" in init_resp or not isinstance(init_resp.get("result"), dict):
            checks.append({"name": "initialize", "ok": False, "detail": f"handshake failed: {init_resp}"})
            return {"healthy": False, "checks": checks}
        res = init_resp["result"]
        server_info = {
            "name": (res.get("serverInfo") or {}).get("name"),
            "version": (res.get("serverInfo") or {}).get("version"),
            "protocolVersion": res.get("protocolVersion"),
            "capabilities": res.get("capabilities"),
        }
        checks.append({"name": "initialize", "ok": True, "detail": f"connected to {server_info['name']} ({server_info['protocolVersion']})"})
        _send(proc, {"jsonrpc": "2.0", "method": "notifications/initialized", "params": {}})

        # 2. tools/list + catalog identity + portable schema dialect check
        _send(proc, {"jsonrpc": "2.0", "id": 2, "method": "tools/list", "params": {}})
        list_resp = _recv_id(proc, 2, timeout)
        tools = (list_resp.get("result") or {}).get("tools")
        if "error" in list_resp or not isinstance(tools, list):
            checks.append({"name": "tools_list", "ok": False, "detail": f"tools/list failed: {list_resp}"})
            return {"healthy": False, "server": server_info, "checks": checks}

        canonical_tools = json.dumps(tools, sort_keys=True, separators=(",", ":")).encode("utf-8")
        tools_list_bytes = len(canonical_tools)
        catalog_digest = hashlib.sha256(canonical_tools).hexdigest()
        tool_names = [t.get("name", "") for t in tools if isinstance(t, dict)]
        dupes = sorted({n for n in tool_names if tool_names.count(n) > 1})
        checks.append(
            {
                "name": "tools_list",
                "ok": len(dupes) == 0,
                "detail": f"{len(tools)} tools ({tools_list_bytes} bytes, sha256={catalog_digest[:12]})"
                + (f"; duplicates={dupes}" if dupes else ""),
            }
        )

        schema_report = schema_check.validate_catalog(tools)
        checks.append(
            {
                "name": "portable_schemas",
                "ok": schema_report["ok"],
                "detail": f"max_schema_bytes={schema_report['max_input_schema_bytes']}, violations={len(schema_report['violations'])}",
            }
        )

        # 3. Optional live probe call
        if probe_tool:
            if probe_tool not in tool_names:
                checks.append({"name": "request_flow", "ok": False, "detail": f"probe tool {probe_tool!r} not in advertised tools"})
            else:
                _send(
                    proc,
                    {
                        "jsonrpc": "2.0",
                        "id": 3,
                        "method": "tools/call",
                        "params": {"name": probe_tool, "arguments": probe_args or {}},
                    },
                )
                call_resp = _recv_id(proc, 3, timeout)
                call_res = call_resp.get("result") or {}
                ok_call = "error" not in call_resp and not call_res.get("isError", False)
                checks.append(
                    {
                        "name": "request_flow",
                        "ok": ok_call,
                        "detail": f"tools/call {probe_tool} {'succeeded' if ok_call else 'failed'}",
                    }
                )
    except Exception as exc:
        checks.append({"name": "runtime", "ok": False, "detail": str(exc)})
    finally:
        try:
            if proc.stdin:
                proc.stdin.close()
        except Exception:
            pass
        try:
            proc.wait(timeout=3)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=3)
        for stream in (proc.stdout, proc.stderr):
            if stream:
                try:
                    stream.close()
                except Exception:
                    pass

    healthy = all(c["ok"] for c in checks) and len(checks) > 0
    return {
        "healthy": healthy,
        "elapsed_ms": int((time.monotonic() - started) * 1000),
        "server": server_info,
        "catalog": {
            "tool_count": len(tool_names),
            "bytes": tools_list_bytes,
            "sha256": catalog_digest,
            "max_input_schema_bytes": schema_report.get("max_input_schema_bytes", 0),
        },
        "checks": checks,
        "schema_violations": schema_report.get("violations", []),
    }


def main() -> int:
    parser = argparse.ArgumentParser(description="Validate an MCP stdio server handshake, catalog digest, and portable schemas.")
    parser.add_argument("--command", default="aimee mcp-serve", help="MCP stdio command to spawn")
    parser.add_argument("--timeout", type=float, default=15.0)
    parser.add_argument("--probe-tool", default=None, help="Optional target-free tool name to call")
    parser.add_argument("--probe-args", default="{}", help="JSON arguments for --probe-tool")
    parser.add_argument("--json", action="store_true")
    args = parser.parse_args()

    report = run_doctor(
        shlex.split(args.command),
        timeout=args.timeout,
        probe_tool=args.probe_tool,
        probe_args=json.loads(args.probe_args),
    )
    if args.json:
        print(json.dumps(report, indent=2))
    else:
        status = "HEALTHY" if report["healthy"] else "UNHEALTHY"
        print(f"mcp-doctor: {status} ({report['catalog']['tool_count']} tools, {report['catalog']['bytes']} bytes, sha256={report['catalog']['sha256'][:12]})")
        for c in report["checks"]:
            mark = "PASS" if c["ok"] else "FAIL"
            print(f"  [{mark}] {c['name']}: {c['detail']}")
    return 0 if report["healthy"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
