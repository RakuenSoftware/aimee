#!/usr/bin/env python3
"""Unit tests for benchmarks/check_drift.py and benchmarks/BASELINE.json."""

from __future__ import annotations

import hashlib
import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from benchmarks.check_drift import (
    DEFAULT_BASELINE,
    check_result_against_baseline,
    main as drift_main,
    validate_baseline_schema,
)
from benchmarks.common.result_schema import make_coverage


def _sample_baseline(*, corpus_sha: str = "", model_id: str = "") -> dict:
    return {
        "schema_version": 1,
        "policy": {
            "update_mode": "operator_only",
            "auto_overwrite_forbidden": True,
            "require_complete": True,
            "raw_artifact_retention_days": 90,
        },
        "provenance": {
            "recorded_at": "2027-01-01T00:00:00Z",
            "git_commit": "abc1234",
        },
        "suites": {
            "locomo": {
                "track": "direct",
                "dataset": "locomo",
                "corpus_sha256": corpus_sha,
                "model_identity": model_id,
                "metrics": {
                    "mrr": {"baseline": 0.50, "band": 0.005, "min_value": 0.45},
                    "recall_5": {"baseline": 0.60, "band": 0.005, "min_value": 0.55},
                },
            }
        },
    }


def _sample_result(
    *,
    mrr: float = 0.50,
    recall_5: float = 0.60,
    corpus_sha: str = "",
    model_id: str = "",
    complete: bool = True,
    with_coverage: bool = True,
) -> dict:
    payload: dict = {
        "status": "ok",
        "system": "aimee",
        "track": "direct",
        "dataset": "locomo",
        "dataset_sha256": corpus_sha or hashlib.sha256(b"locomo").hexdigest(),
        "model_identity": model_id,
        "cancelled": False,
        "cleanup": {"ok": True, "sessions_closed": 10},
        "metrics": {"mrr": mrr, "recall_5": recall_5, "cases": 100},
        "summary": {"overall_accuracy": 0.60},
    }
    if with_coverage:
        payload["coverage"] = make_coverage(
            max_samples=0 if complete else 2,
            samples_run=10 if complete else 2,
            questions_run=100 if complete else 20,
        )
    return payload


class CheckDriftTest(unittest.TestCase):
    def test_committed_baseline_is_valid(self) -> None:
        self.assertTrue(DEFAULT_BASELINE.is_file(), "benchmarks/BASELINE.json must exist")
        baseline = json.loads(DEFAULT_BASELINE.read_text(encoding="utf-8"))
        self.assertEqual(validate_baseline_schema(baseline), [])

    def test_pass_within_band(self) -> None:
        sha = hashlib.sha256(b"locomo-v1").hexdigest()
        baseline = _sample_baseline(corpus_sha=sha, model_id="a25m-v1")
        result = _sample_result(mrr=0.496, recall_5=0.596, corpus_sha=sha, model_id="a25m-v1")
        failures = check_result_against_baseline(result, baseline, source="run.json")
        self.assertEqual(failures, [])

    def test_regression_fails_outside_band(self) -> None:
        baseline = _sample_baseline()
        result = _sample_result(mrr=0.490, recall_5=0.60)
        failures = check_result_against_baseline(result, baseline, source="run.json")
        self.assertTrue(any("regressed" in f and "mrr" in f for f in failures), failures)

    def test_incompatible_corpus_sha_refused(self) -> None:
        pinned = hashlib.sha256(b"corpus-a").hexdigest()
        other = hashlib.sha256(b"corpus-b").hexdigest()
        baseline = _sample_baseline(corpus_sha=pinned)
        result = _sample_result(corpus_sha=other)
        failures = check_result_against_baseline(result, baseline, source="run.json")
        self.assertTrue(any("corpus_sha256" in f for f in failures), failures)

    def test_incompatible_model_identity_refused(self) -> None:
        baseline = _sample_baseline(model_id="a25m-v1")
        result = _sample_result(model_id="nomic-v2")
        failures = check_result_against_baseline(result, baseline, source="run.json")
        self.assertTrue(any("model_identity" in f for f in failures), failures)

    def test_capped_run_rejected_by_require_complete(self) -> None:
        baseline = _sample_baseline()
        capped = _sample_result(complete=False)
        failures = check_result_against_baseline(capped, baseline, source="capped.json")
        self.assertTrue(any("complete run" in f for f in failures), failures)

    def test_coverage_free_run_rejected_by_require_complete(self) -> None:
        baseline = _sample_baseline()
        uncovered = _sample_result(with_coverage=False)
        failures = check_result_against_baseline(uncovered, baseline, source="legacy.json")
        self.assertTrue(any("no coverage block" in f for f in failures), failures)

    def test_cancelled_and_failed_cleanup_rejected(self) -> None:
        baseline = _sample_baseline()
        cancelled = _sample_result()
        cancelled["cancelled"] = True
        self.assertTrue(
            any("cancelled" in f for f in check_result_against_baseline(cancelled, baseline))
        )
        dirty = _sample_result()
        dirty["cleanup"] = {"ok": False, "error": "drop db failed"}
        self.assertTrue(
            any("cleanup failed" in f for f in check_result_against_baseline(dirty, baseline))
        )

    def test_cli_validate_and_file_check(self) -> None:
        self.assertEqual(drift_main(["--validate-baseline", "--baseline", str(DEFAULT_BASELINE)]), 0)
        with tempfile.TemporaryDirectory() as td:
            base_path = Path(td) / "BASELINE.json"
            res_ok = Path(td) / "ok.json"
            res_bad = Path(td) / "bad.json"
            base_path.write_text(json.dumps(_sample_baseline()), encoding="utf-8")
            res_ok.write_text(json.dumps(_sample_result()), encoding="utf-8")
            res_bad.write_text(json.dumps(_sample_result(mrr=0.10)), encoding="utf-8")

            self.assertEqual(drift_main(["--baseline", str(base_path), str(res_ok)]), 0)
            self.assertEqual(drift_main(["--baseline", str(base_path), str(res_bad)]), 1)

            # Verify check_drift.py never modifies BASELINE.json.
            before = base_path.read_text(encoding="utf-8")
            subprocess.run(
                [sys.executable, str(ROOT / "benchmarks/check_drift.py"), "--baseline", str(base_path), str(res_ok)],
                check=True,
                capture_output=True,
                text=True,
            )
            self.assertEqual(base_path.read_text(encoding="utf-8"), before)


if __name__ == "__main__":
    unittest.main()
