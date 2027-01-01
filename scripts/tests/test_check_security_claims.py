#!/usr/bin/env python3
"""Tests for digest-bound owner checks and proof authority validation in check-security-claims.py."""

import importlib.util
import json
import tempfile
import unittest
from pathlib import Path

SCRIPT = Path(__file__).resolve().parents[1] / "check-security-claims.py"
SPEC = importlib.util.spec_from_file_location("check_security_claims", SCRIPT)
assert SPEC and SPEC.loader
MOD = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(MOD)


def _write_fixture(root: Path, claims: list[dict]) -> None:
    (root / "docs").mkdir(parents=True, exist_ok=True)
    (root / "src").mkdir(parents=True, exist_ok=True)
    (root / "tests").mkdir(parents=True, exist_ok=True)
    (root / "src/owner.c").write_text("int guard(void) { return 1; }\n")
    (root / "tests/test_guard.c").write_text("int main(void) { return 0; }\n")
    (root / "docs/SECURITY.md").write_text("Claim SEC-01 is documented here.\n")
    (root / "docs/security-claims.json").write_text(json.dumps({"claims": claims}, indent=2))


def _base_claim(**overrides: object) -> dict:
    claim: dict = {
        "id": "SEC-01",
        "artifacts": ["src/owner.c"],
        "default": "enabled",
        "boundary": "module",
        "owner": "security",
        "tests": ["tests/test_guard.c"],
        "evidence": "unit test",
        "limitations": "none",
    }
    claim.update(overrides)
    return claim


class TestCheckSecurityClaims(unittest.TestCase):
    def test_valid_authority_and_matching_owner_digest_pass(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            _write_fixture(root, [])
            digest = MOD.digest_files(root, ["src/owner.c"])
            _write_fixture(
                root,
                [
                    _base_claim(
                        authority="packaged-process",
                        owner_files=["src/owner.c"],
                        owner_sha256=digest,
                    )
                ],
            )
            count, errors = MOD.validate_claims(root)
            self.assertEqual(count, 1)
            self.assertEqual(errors, [])

    def test_stale_owner_digest_and_invalid_authority_fail(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            _write_fixture(
                root,
                [
                    _base_claim(
                        authority="vibes",
                        owner_files=["src/owner.c"],
                        owner_sha256="0" * 64,
                    )
                ],
            )
            _, errors = MOD.validate_claims(root)
            joined = "\n".join(errors)
            self.assertIn("invalid proof authority", joined)
            self.assertIn("stale owner_sha256", joined)

    def test_owner_digest_without_owner_files_fails(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            _write_fixture(root, [_base_claim(owner_sha256="0" * 64)])
            _, errors = MOD.validate_claims(root)
            self.assertTrue(any("owner_sha256 requires owner_files" in e for e in errors))


if __name__ == "__main__":
    unittest.main()
