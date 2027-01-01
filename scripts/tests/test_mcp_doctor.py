#!/usr/bin/env python3
import sys
from pathlib import Path
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import mcp_doctor  # noqa: E402

MOCK_SERVER = r"""
import json, sys
for line in sys.stdin:
    msg = json.loads(line)
    if "id" not in msg:
        continue
    m = msg["method"]
    mid = msg["id"]
    if m == "initialize":
        resp = {"jsonrpc": "2.0", "id": mid, "result": {"protocolVersion": "2024-11-05", "capabilities": {"tools": {"listChanged": True}}, "serverInfo": {"name": "mock-aimee", "version": "1.0"}}}
    elif m == "tools/list":
        resp = {"jsonrpc": "2.0", "id": mid, "result": {"tools": [{"name": "get_identity", "description": "Return active identity.", "inputSchema": {"type": "object", "properties": {}}}]}}
    elif m == "tools/call":
        resp = {"jsonrpc": "2.0", "id": mid, "result": {"content": [{"type": "text", "text": "ok"}]}}
    else:
        resp = {"jsonrpc": "2.0", "id": mid, "error": {"code": -32601, "message": "not found"}}
    sys.stdout.write(json.dumps(resp) + "\n")
    sys.stdout.flush()
"""


class TestMcpDoctor(unittest.TestCase):
    def test_live_stdio_handshake_catalog_and_probe(self):
        report = mcp_doctor.run_doctor(
            [sys.executable, "-c", MOCK_SERVER],
            probe_tool="get_identity",
        )
        self.assertTrue(report["healthy"], report)
        self.assertEqual(report["catalog"]["tool_count"], 1)
        self.assertEqual(len(report["catalog"]["sha256"]), 64)
        names = {c["name"]: c["ok"] for c in report["checks"]}
        self.assertTrue(names["initialize"])
        self.assertTrue(names["tools_list"])
        self.assertTrue(names["portable_schemas"])
        self.assertTrue(names["request_flow"])


if __name__ == "__main__":
    unittest.main()
