#!/usr/bin/env python3
"""Plant tests for scripts/check-v1-stability.py."""

from __future__ import annotations

import copy
import importlib.util
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
MOD_PATH = ROOT / "scripts" / "check-v1-stability.py"
SPEC = importlib.util.spec_from_file_location("check_v1_stability", MOD_PATH)
assert SPEC and SPEC.loader
mod = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(mod)


def _sample_spec(version: str = "1.0.0") -> dict:
    return {
        "info": {"title": "test", "version": version},
        "paths": {
            "/health": {
                "get": {
                    "parameters": [
                        {"name": "verbose", "in": "query", "required": False, "schema": {"type": "boolean"}}
                    ],
                    "responses": {"200": {"description": "ok"}},
                }
            },
            "/docs": {
                "post": {
                    "requestBody": {
                        "required": False,
                        "content": {
                            "application/json": {
                                "schema": {"type": "object", "required": ["title"]}
                            }
                        },
                    },
                    "responses": {"200": {"description": "ok"}, "400": {"description": "bad"}},
                }
            },
        },
    }


class TestV1Stability(unittest.TestCase):
    def test_identical_surface_passes(self) -> None:
        s = _sample_spec()
        snap = mod.build_snapshot(s, s)
        breaking, additive = mod.diff_snapshots(snap, copy.deepcopy(snap))
        self.assertEqual(breaking, [])
        self.assertEqual(additive, [])

    def test_removed_endpoint_is_breaking(self) -> None:
        base = _sample_spec()
        locked = mod.build_snapshot(base, base)
        mutated = _sample_spec()
        del mutated["paths"]["/docs"]
        current = mod.build_snapshot(mutated, base)
        breaking, _ = mod.diff_snapshots(locked, current)
        self.assertTrue(any("endpoint removed: POST /docs" in b for b in breaking))

    def test_optional_param_becoming_required_is_breaking(self) -> None:
        base = _sample_spec()
        locked = mod.build_snapshot(base, base)
        mutated = _sample_spec()
        mutated["paths"]["/health"]["get"]["parameters"][0]["required"] = True
        current = mod.build_snapshot(mutated, base)
        breaking, _ = mod.diff_snapshots(locked, current)
        self.assertTrue(any("became required" in b for b in breaking))

    def test_new_required_body_field_is_breaking(self) -> None:
        base = _sample_spec()
        locked = mod.build_snapshot(base, base)
        mutated = _sample_spec()
        mutated["paths"]["/docs"]["post"]["requestBody"]["content"]["application/json"]["schema"]["required"].append("scope")
        current = mod.build_snapshot(mutated, base)
        breaking, _ = mod.diff_snapshots(locked, current)
        self.assertTrue(any("added required body field 'scope'" in b for b in breaking))

    def test_additive_endpoint_is_non_breaking_drift(self) -> None:
        base = _sample_spec()
        locked = mod.build_snapshot(base, base)
        mutated = _sample_spec()
        mutated["paths"]["/ping"] = {"get": {"responses": {"200": {"description": "pong"}}}}
        current = mod.build_snapshot(mutated, base)
        breaking, additive = mod.diff_snapshots(locked, current)
        self.assertEqual(breaking, [])
        self.assertTrue(any("endpoint added: GET /ping" in a for a in additive))


if __name__ == "__main__":
    unittest.main()
