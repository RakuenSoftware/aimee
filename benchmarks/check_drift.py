#!/usr/bin/env python3
"""Standing benchmark drift gate comparing complete scored runs to BASELINE.json."""

from __future__ import annotations

import argparse
import json
import math
import os
import sys
from pathlib import Path
from typing import Any

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from benchmarks.common.result_schema import require_complete_run


DEFAULT_BASELINE = Path(__file__).resolve().parent / "BASELINE.json"


def validate_baseline_schema(baseline: dict[str, Any]) -> list[str]:
    errors: list[str] = []
    if not isinstance(baseline, dict):
        return ["baseline must be a JSON object"]
    if baseline.get("schema_version") != 1:
        errors.append("baseline schema_version must be 1")
    policy = baseline.get("policy")
    if not isinstance(policy, dict):
        errors.append("baseline missing policy object")
    else:
        if policy.get("auto_overwrite_forbidden") is not True:
            errors.append("baseline policy.auto_overwrite_forbidden must be true")
        if policy.get("require_complete") is not True:
            errors.append("baseline policy.require_complete must be true")
        retention = policy.get("raw_artifact_retention_days")
        if not isinstance(retention, int) or retention < 1:
            errors.append("baseline policy.raw_artifact_retention_days must be a positive int")
    provenance = baseline.get("provenance")
    if not isinstance(provenance, dict) or not provenance.get("git_commit") or not provenance.get("recorded_at"):
        errors.append("baseline provenance requires recorded_at and git_commit")
    suites = baseline.get("suites")
    if not isinstance(suites, dict) or not suites:
        errors.append("baseline suites must be a non-empty mapping")
        return errors
    for suite_name, entry in suites.items():
        if not isinstance(entry, dict):
            errors.append(f"suite {suite_name!r}: must be an object")
            continue
        metrics = entry.get("metrics")
        if not isinstance(metrics, dict) or not metrics:
            errors.append(f"suite {suite_name!r}: metrics must be non-empty")
            continue
        for metric_name, spec in metrics.items():
            if not isinstance(spec, dict):
                errors.append(f"suite {suite_name!r} metric {metric_name!r}: must be an object")
                continue
            for num_field in ("baseline", "band", "min_value"):
                if num_field in spec and spec[num_field] is not None:
                    val = spec[num_field]
                    if not isinstance(val, (int, float)) or isinstance(val, bool) or math.isnan(val) or math.isinf(val):
                        errors.append(f"suite {suite_name!r} metric {metric_name!r}: invalid {num_field}")
            if "band" in spec and isinstance(spec["band"], (int, float)) and spec["band"] < 0:
                errors.append(f"suite {suite_name!r} metric {metric_name!r}: band must be >= 0")
            if "baseline" not in spec and "min_value" not in spec:
                errors.append(f"suite {suite_name!r} metric {metric_name!r}: requires baseline or min_value")
    return errors


def _extract_metrics(payload: dict[str, Any]) -> dict[str, float]:
    extracted: dict[str, float] = {}
    for container_key in ("summary", "metrics"):
        container = payload.get(container_key)
        if isinstance(container, dict):
            for key, value in container.items():
                if isinstance(value, (int, float)) and not isinstance(value, bool) and not math.isnan(value):
                    extracted[key] = float(value)
    overall = payload.get("overall")
    if isinstance(overall, dict):
        for section in overall.get("sections", []):
            if isinstance(section, dict) and isinstance(section.get("metrics"), dict):
                for key, value in section["metrics"].items():
                    if isinstance(value, (int, float)) and not isinstance(value, bool) and not math.isnan(value):
                        extracted.setdefault(key, float(value))
    return extracted


def _extract_dataset_hash(payload: dict[str, Any]) -> str:
    for key in ("dataset_sha256", "dataset_hash"):
        val = payload.get(key)
        if isinstance(val, str) and val.strip():
            return val.strip()
    inv = payload.get("dataset_inventory")
    if isinstance(inv, dict) and isinstance(inv.get("dataset_sha256"), str):
        return inv["dataset_sha256"].strip()
    return ""


def _extract_model_identity(payload: dict[str, Any]) -> str:
    for key in ("model_identity", "target_model", "embedder_id"):
        val = payload.get(key)
        if isinstance(val, str) and val.strip():
            return val.strip()
    manifest = payload.get("manifest")
    if isinstance(manifest, dict):
        val = manifest.get("embedding_identity")
        if isinstance(val, str) and val.strip():
            return val.strip()
    return ""


def check_result_against_baseline(
    payload: dict[str, Any],
    baseline: dict[str, Any],
    *,
    suite_override: str | None = None,
    source: str = "<result>",
    require_complete: bool = True,
) -> list[str]:
    """Compare one result payload against baseline; return list of failure messages."""
    failures: list[str] = []

    schema_errors = validate_baseline_schema(baseline)
    if schema_errors:
        return [f"invalid baseline: {err}" for err in schema_errors]

    if payload.get("cancelled") is True:
        failures.append(f"{source}: run was cancelled and is ineligible for drift gating")

    cleanup = payload.get("cleanup")
    if isinstance(cleanup, dict) and cleanup.get("ok") is not True:
        failures.append(f"{source}: cleanup failed ({cleanup.get('error', 'unknown error')})")

    status = payload.get("status")
    if status is not None and status != "ok":
        failures.append(f"{source}: run status is {status!r}, want 'ok'")

    if require_complete:
        try:
            require_complete_run(payload, "drift gate", source=source)
        except ValueError as exc:
            failures.append(str(exc))

    suite_name = suite_override or str(payload.get("dataset") or payload.get("suite") or "").strip()
    if not suite_name:
        failures.append(f"{source}: cannot determine suite/dataset name")
        return failures

    suites = baseline["suites"]
    if suite_name not in suites:
        failures.append(f"{source}: unknown suite {suite_name!r} (not declared in BASELINE.json)")
        return failures

    spec = suites[suite_name]

    expected_track = spec.get("track")
    got_track = payload.get("track")
    if expected_track and got_track and got_track != expected_track:
        failures.append(
            f"{source}: track mismatch for {suite_name!r} (got {got_track!r}, baseline expects {expected_track!r})"
        )

    expected_corpus = str(spec.get("corpus_sha256") or "").strip()
    got_corpus = _extract_dataset_hash(payload)
    if expected_corpus:
        if not got_corpus:
            failures.append(f"{source}: missing dataset_sha256/dataset_hash (baseline pins {expected_corpus})")
        elif got_corpus != expected_corpus:
            failures.append(
                f"{source}: incompatible corpus_sha256 for {suite_name!r} "
                f"(got {got_corpus}, baseline pins {expected_corpus})"
            )

    expected_model = str(spec.get("model_identity") or "").strip()
    got_model = _extract_model_identity(payload)
    if expected_model:
        if not got_model:
            failures.append(f"{source}: missing model/embedder identity (baseline pins {expected_model!r})")
        elif got_model != expected_model:
            failures.append(
                f"{source}: incompatible model_identity for {suite_name!r} "
                f"(got {got_model!r}, baseline pins {expected_model!r})"
            )

    expected_judge = str(spec.get("judge_profile") or "").strip()
    got_judge = str(payload.get("judge_profile") or "").strip()
    if expected_judge and got_judge != expected_judge:
        failures.append(
            f"{source}: incompatible judge_profile for {suite_name!r} "
            f"(got {got_judge!r}, baseline pins {expected_judge!r})"
        )

    observed = _extract_metrics(payload)
    for metric_name, bounds in spec["metrics"].items():
        if metric_name not in observed:
            failures.append(f"{source}: missing required metric {metric_name!r} for suite {suite_name!r}")
            continue
        val = observed[metric_name]
        if "baseline" in bounds and bounds["baseline"] is not None:
            base_val = float(bounds["baseline"])
            band = float(bounds.get("band", 0.0))
            floor = base_val - band
            if val < floor - 1e-12:
                failures.append(
                    f"{source}: metric {suite_name}.{metric_name} regressed: "
                    f"got {val:.6f} < allowed floor {floor:.6f} (baseline={base_val:.6f}, band=±{band:.6f})"
                )
        if "min_value" in bounds and bounds["min_value"] is not None:
            min_val = float(bounds["min_value"])
            if val < min_val - 1e-12:
                failures.append(
                    f"{source}: metric {suite_name}.{metric_name} below absolute floor: "
                    f"got {val:.6f} < min_value {min_val:.6f}"
                )

    return failures


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="Compare complete benchmark results against benchmarks/BASELINE.json."
    )
    parser.add_argument(
        "result_files",
        nargs="*",
        help="One or more scored benchmark JSON result files.",
    )
    parser.add_argument(
        "--baseline",
        type=Path,
        default=DEFAULT_BASELINE,
        help="Path to BASELINE.json (default: benchmarks/BASELINE.json).",
    )
    parser.add_argument(
        "--suite",
        default=None,
        help="Optional explicit suite name override when checking a single result file.",
    )
    parser.add_argument(
        "--require-complete",
        action="store_true",
        default=True,
        help="Require every result file to prove an uncapped complete run (always enforced).",
    )
    parser.add_argument(
        "--validate-baseline",
        action="store_true",
        help="Validate BASELINE.json schema without requiring result files.",
    )
    return parser


def main(argv: list[str] | None = None) -> int:
    args = build_parser().parse_args(argv)
    if not args.baseline.is_file():
        print(f"check_drift: ERROR: baseline file not found: {args.baseline}", file=sys.stderr)
        return 1
    try:
        baseline = json.loads(args.baseline.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        print(f"check_drift: ERROR: failed reading baseline {args.baseline}: {exc}", file=sys.stderr)
        return 1

    schema_errors = validate_baseline_schema(baseline)
    if schema_errors:
        for err in schema_errors:
            print(f"check_drift: ERROR: {err}", file=sys.stderr)
        return 1

    if args.validate_baseline and not args.result_files:
        print(
            f"check_drift: baseline ok ({args.baseline.name}: "
            f"{len(baseline['suites'])} suite(s))"
        )
        return 0

    if not args.result_files:
        print("check_drift: ERROR: provide at least one result file or --validate-baseline", file=sys.stderr)
        return 2

    all_failures: list[str] = []
    for item in args.result_files:
        path = Path(item)
        if not path.is_file():
            all_failures.append(f"{path}: result file not found")
            continue
        try:
            payload = json.loads(path.read_text(encoding="utf-8"))
        except (OSError, json.JSONDecodeError) as exc:
            all_failures.append(f"{path}: invalid JSON: {exc}")
            continue
        failures = check_result_against_baseline(
            payload,
            baseline,
            suite_override=args.suite,
            source=str(path),
            require_complete=True,
        )
        if failures:
            all_failures.extend(failures)
        else:
            suite_name = args.suite or payload.get("dataset") or payload.get("suite")
            print(f"check_drift: PASS {path} (suite={suite_name})")

    if all_failures:
        for msg in all_failures:
            print(f"check_drift: FAIL: {msg}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
