#!/usr/bin/env python3
"""Regression tests for scripts/gen-db1-client.py."""

import importlib.util
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "scripts" / "gen-db1-client.py"


def load_module():
    spec = importlib.util.spec_from_file_location("gen_db1_client", SCRIPT)
    assert spec is not None and spec.loader is not None
    mod = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = mod
    spec.loader.exec_module(mod)
    return mod


class GenDb1ClientTest(unittest.TestCase):
    def test_managed_families_match_catalog_byte_for_byte(self):
        mod = load_module()
        self.assertEqual(mod.main(["--check"]), 0)

    def test_all_managed_families_present_in_catalog(self):
        mod = load_module()
        by_family = mod.load_family_ops(mod.CATALOG)
        for fam in mod.MANAGED_FAMILIES:
            self.assertIn(fam, by_family)
            rendered = mod.render_family(fam, by_family[fam])
            self.assertIn(f"AIMEE_DB1_EVENT_{fam.upper()}", rendered)
            self.assertIn("/* clang-format off */", rendered)


if __name__ == "__main__":
    unittest.main()
