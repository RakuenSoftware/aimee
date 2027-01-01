#!/usr/bin/env python3
"""Plant tests for scripts/check-config-authority-surface.py (stdlib-only, -I -S safe)."""

from __future__ import annotations

import importlib.util
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
MOD_PATH = ROOT / "scripts" / "check-config-authority-surface.py"
SPEC = importlib.util.spec_from_file_location("check_config_authority_surface", MOD_PATH)
assert SPEC and SPEC.loader
mod = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(mod)


class TestConfigAuthoritySurface(unittest.TestCase):
    def test_valid_allowlist_passes(self) -> None:
        errs = mod.validate_allowlist({
            "schema_version": 1,
            "worktree_authority_precedence": {"config_key": "require_session_worktree"},
            "env_only_exceptions": [
                {"name": "AIMEE_ALLOW_MAIN_CHECKOUT", "category": "security_control", "owner": "workspace", "rationale": "explicit opt-in"}
            ],
        })
        self.assertEqual(errs, [])

    def test_missing_owner_or_duplicate_fails(self) -> None:
        errs = mod.validate_allowlist({
            "schema_version": 1,
            "worktree_authority_precedence": {"config_key": "require_session_worktree"},
            "env_only_exceptions": [
                {"name": "AIMEE_X", "category": "secret", "owner": "", "rationale": "r"},
                {"name": "AIMEE_X", "category": "secret", "owner": "core", "rationale": "r"},
            ],
        })
        self.assertTrue(any("missing owner" in e for e in errs))
        self.assertTrue(any("duplicate" in e for e in errs))

    def test_hardcoded_kb_cache_minus_one_is_caught(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            p = Path(td) / "server_main.c"
            p.write_text("int main(void) { kb_cache_configure(-1); }\n", encoding="utf-8")
            errs = mod.check_kb_cache_configured(p)
            self.assertEqual(len(errs), 1)

            p.write_text("int main(void) { kb_cache_configure(ttl); }\n", encoding="utf-8")
            self.assertEqual(mod.check_kb_cache_configured(p), [])


if __name__ == "__main__":
    unittest.main()
