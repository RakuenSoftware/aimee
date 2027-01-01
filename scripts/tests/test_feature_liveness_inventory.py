#!/usr/bin/env python3
"""Unit and plant-tests for scripts/check_feature_liveness_inventory.py."""

from __future__ import annotations

from datetime import date
import importlib.util
import json
from pathlib import Path
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "scripts/check_feature_liveness_inventory.py"


def _load_module():
    spec = importlib.util.spec_from_file_location("check_feature_liveness_inventory", SCRIPT)
    assert spec is not None and spec.loader is not None
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


class FeatureLivenessInventoryTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.mod = _load_module()

    def _copy_ledger(self, tmp: Path) -> tuple[Path, dict]:
        data = json.loads((ROOT / self.mod.LEDGER_REL).read_text(encoding="utf-8"))
        out = tmp / "ledger.json"
        out.write_text(json.dumps(data, indent=2), encoding="utf-8")
        return out, data

    def test_committed_ledger_passes(self) -> None:
        counts = self.mod.validate_ledger(ROOT, today=date(2027, 1, 1))
        self.assertGreater(counts["total"], 100)
        self.assertGreater(counts["retain/move"], 0)
        self.assertGreater(counts["replace-then-delete"], 0)

    def test_plant_unclassified_cluster_fails_deterministically(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            out, data = self._copy_ledger(Path(td))
            removed = data["clusters"].pop(0)
            out.write_text(json.dumps(data, indent=2), encoding="utf-8")
            with self.assertRaises(self.mod.CheckError) as ctx:
                self.mod.validate_ledger(ROOT, today=date(2027, 1, 1), ledger_path=out)
            self.assertIn("unclassified-clusters", str(ctx.exception))
            self.assertIn(removed["id"], str(ctx.exception))

    def test_plant_fresh_discovered_directory_fails(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            fake_root = Path(td)
            (fake_root / "server-go/modules/alpha").mkdir(parents=True)
            (fake_root / "server-go/modules/planted-unreviewed").mkdir(parents=True)
            ledger = fake_root / "docs/audit/feature-liveness-inventory.json"
            ledger.parent.mkdir(parents=True)
            ledger.write_text(
                json.dumps(
                    {
                        "schema_version": 1,
                        "clusters": [
                            {
                                "id": "go-module:alpha",
                                "owner": "alpha",
                                "disposition": "retain/move",
                                "evidence_kind": "production_consumer",
                                "consumer_or_journey": "Active alpha runtime stage consumed by server.",
                            }
                        ],
                    }
                ),
                encoding="utf-8",
            )
            with self.assertRaises(self.mod.CheckError) as ctx:
                self.mod.validate_ledger(fake_root, today=date(2027, 1, 1))
            self.assertIn("go-module:planted-unreviewed", str(ctx.exception))

    def test_plant_expired_entry_fails_deterministically(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            out, data = self._copy_ledger(Path(td))
            target = next(c for c in data["clusters"] if c["disposition"] == "replace-then-delete")
            target["expires_on"] = "2026-12-31"
            out.write_text(json.dumps(data, indent=2), encoding="utf-8")
            with self.assertRaises(self.mod.CheckError) as ctx:
                self.mod.validate_ledger(ROOT, today=date(2027, 1, 1), ledger_path=out)
            self.assertIn("expired-disposition", str(ctx.exception))
            self.assertIn(target["id"], str(ctx.exception))

    def test_plant_excluded_self_evidence_fails(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            out, data = self._copy_ledger(Path(td))
            target = next(c for c in data["clusters"] if c["disposition"] == "retain/move")
            target["evidence_kind"] = "self_registration"
            out.write_text(json.dumps(data, indent=2), encoding="utf-8")
            with self.assertRaises(self.mod.CheckError) as ctx:
                self.mod.validate_ledger(ROOT, today=date(2027, 1, 1), ledger_path=out)
            self.assertIn("excluded-liveness-evidence", str(ctx.exception))

    def test_plant_orphan_cluster_fails(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            out, data = self._copy_ledger(Path(td))
            data["clusters"].append(
                {
                    "id": "go-module:nonexistent-ghost",
                    "owner": "ghost",
                    "disposition": "retain/move",
                    "evidence_kind": "production_consumer",
                    "consumer_or_journey": "Ghost consumer that no longer exists.",
                }
            )
            out.write_text(json.dumps(data, indent=2), encoding="utf-8")
            with self.assertRaises(self.mod.CheckError) as ctx:
                self.mod.validate_ledger(ROOT, today=date(2027, 1, 1), ledger_path=out)
            self.assertIn("orphan-clusters", str(ctx.exception))
            self.assertIn("go-module:nonexistent-ghost", str(ctx.exception))

    def test_plant_missing_accountability_metadata_fails(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            out, data = self._copy_ledger(Path(td))
            target = next(c for c in data["clusters"] if c["disposition"] == "replace-then-delete")
            del target["rollback_owner"]
            out.write_text(json.dumps(data, indent=2), encoding="utf-8")
            with self.assertRaises(self.mod.CheckError) as ctx:
                self.mod.validate_ledger(ROOT, today=date(2027, 1, 1), ledger_path=out)
            self.assertIn("missing-rollback_owner", str(ctx.exception))


if __name__ == "__main__":
    unittest.main()
