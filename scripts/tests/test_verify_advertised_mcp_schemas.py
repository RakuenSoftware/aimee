#!/usr/bin/env python3
import sys
from pathlib import Path
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import verify_advertised_mcp_schemas as v  # noqa: E402


class TestVerifyAdvertisedMcpSchemas(unittest.TestCase):
    def test_valid_portable_catalog_passes(self):
        tools = [
            {
                "name": "memory_get",
                "description": "Read one memory row by id.",
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "id": {
                            "anyOf": [
                                {"type": "integer", "minimum": 1},
                                {"type": "string", "pattern": "^[1-9][0-9]*$"},
                            ]
                        },
                        "tags": {"type": "array", "items": {"type": "string"}},
                    },
                    "required": ["id"],
                },
            }
        ]
        report = v.validate_catalog(tools)
        self.assertTrue(report["ok"], report)
        self.assertEqual(report["tool_count"], 1)
        self.assertEqual(report["pattern_count"], 1)

    def test_rejects_oneof_type_list_missing_items_and_size_cap(self):
        big_desc = "x" * 5100
        tools = [
            {
                "name": "bad_tool",
                "description": "Bad schema",
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "id": {"oneOf": [{"type": "integer"}, {"type": "string"}]},
                        "nullable": {"type": ["string", "null"]},
                        "tags": {"type": "array"},
                        "huge": {"type": "string", "description": big_desc},
                    },
                },
            }
        ]
        report = v.validate_catalog(tools)
        self.assertFalse(report["ok"])
        rules = {item["rule"] for item in report["violations"]}
        self.assertIn("forbidden-keyword", rules)
        self.assertIn("type-list", rules)
        self.assertIn("array-items", rules)
        self.assertIn("input-bytes", rules)


if __name__ == "__main__":
    unittest.main()
