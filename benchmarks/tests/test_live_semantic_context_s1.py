from __future__ import annotations

import importlib.util
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest import mock


ROOT = Path(__file__).resolve().parents[2]
BASE = ROOT / "benchmarks" / "live-semantic-context"


def load_runner():
    spec = importlib.util.spec_from_file_location("s1_paired_runner", BASE / "run_s1_paired_study.py")
    assert spec and spec.loader
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def load_summarizer():
    spec = importlib.util.spec_from_file_location(
        "s1_result_summarizer", BASE / "summarize_s1_results.py"
    )
    assert spec and spec.loader
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def load_candidate_probe():
    spec = importlib.util.spec_from_file_location(
        "s1_candidate_probe", BASE / "run_s1_candidate_probe.py"
    )
    assert spec and spec.loader
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def load_release_validator():
    spec = importlib.util.spec_from_file_location(
        "s1_release_validator", BASE / "validate_s1_release_candidate.py"
    )
    assert spec and spec.loader
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


# Historical validator regression fixtures must not move with the application.
# The 1.1 memory replacement intentionally changes these host surfaces; it does
# not inherit the frozen S1 study's certificate. The validator itself still
# rejects unreviewed source changes when invoked on a descendant checkout.
HISTORICAL_RELEASE = "53e5ccf2b6b5093ecf904a279d36d2f9f31c973f"


def historical_release_source(path):
    return subprocess.run(["git", "show", f"{HISTORICAL_RELEASE}:{path}"], cwd=ROOT,
                          check=True, capture_output=True, text=True).stdout


LIVE_READ_TEXT = Path.read_text
_VALIDATOR = load_release_validator()
# Build manifests are verified by running `make --dry-run` against the live
# `src/` tree, so keep them on the live tree while pinning historical source
# files to HISTORICAL_RELEASE.
HISTORICAL_PROTECTED_PATHS = tuple(
    p for p in _VALIDATOR.PROTECTED_PATHS if p not in _VALIDATOR.BUILD_PATHS
)


def historical_protected_text(path, *args, **kwargs):
    try:
        relative = path.relative_to(ROOT).as_posix()
    except ValueError:
        return LIVE_READ_TEXT(path, *args, **kwargs)
    if relative in HISTORICAL_PROTECTED_PATHS:
        return historical_release_source(relative)
    return LIVE_READ_TEXT(path, *args, **kwargs)


class LiveSemanticContextS1Test(unittest.TestCase):
    def test_contract_and_instrumentation_pins(self) -> None:
        subprocess.run(
            ["python3", str(BASE / "validate_s1_contract.py")], cwd=ROOT, check=True,
            capture_output=True, text=True,
        )

    def test_per_task_arm_order_is_deterministic(self) -> None:
        runner = load_runner()
        manifest = json.loads((BASE / "s1-task-manifest.json").read_text())
        task = manifest["tasks"][0]
        first = [arm for _, arm in runner.arm_plan([task], 41904)]
        second = [arm for _, arm in runner.arm_plan([task], 41904)]
        self.assertEqual(first, second)
        self.assertEqual(set(first), set(runner.ARMS))

    def test_production_mcp_surface_is_exact_and_reads_checked_files(self) -> None:
        workspace = BASE / "fixtures" / "go"
        with tempfile.TemporaryDirectory(prefix="aimee-s1-mcp-test-") as temporary:
            log_path = Path(temporary) / "tools.jsonl"
            env = {
                **os.environ,
                "S1_WORKSPACE": str(workspace),
                "S1_ARM": "production",
                "S1_TOOL_LOG": str(log_path),
            }
            requests = [
                {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {}},
                {"jsonrpc": "2.0", "id": 2, "method": "tools/list", "params": {}},
                {"jsonrpc": "2.0", "id": 3, "method": "tools/call", "params": {
                    "name": "file_read", "arguments": {"path": "main.go"},
                }},
            ]
            completed = subprocess.run(
                ["python3", str(BASE / "s1_mcp_server.py")],
                input="".join(json.dumps(item) + "\n" for item in requests),
                env=env, text=True, capture_output=True, timeout=10, check=True,
            )
            responses = [json.loads(line) for line in completed.stdout.splitlines()]
            tools = responses[1]["result"]["tools"]
            self.assertEqual([item["name"] for item in tools], [
                "local_text_search", "local_structure_search", "file_read",
                "code_span_get", "file_edit", "test_execution",
            ])
            result = responses[2]["result"]["structuredContent"]
            self.assertEqual(result["status"], "ok")
            self.assertIn("func add", result["content"])
            records = [json.loads(line) for line in log_path.read_text().splitlines()]
            self.assertEqual([record["tool"] for record in records], ["file_read"])

    def test_location_surface_translates_checked_absolute_paths(self) -> None:
        workspace = (BASE / "fixtures" / "go").resolve()
        with tempfile.TemporaryDirectory(prefix="aimee-s1-location-test-") as temporary:
            temporary_path = Path(temporary)
            bridge = temporary_path / "bridge.py"
            bridge.write_text(
                "#!/usr/bin/env python3\n"
                "import json,sys\n"
                "for line in sys.stdin:\n"
                " request=json.loads(line)\n"
                " anchor=request['anchors'][0]\n"
                " print(json.dumps({'status':'ok','locations':[anchor]}), flush=True)\n"
            )
            bridge.chmod(0o700)
            log_path = temporary_path / "tools.jsonl"
            env = {
                **os.environ,
                "S1_WORKSPACE": str(workspace), "S1_ARM": "location_only",
                "S1_TOOL_LOG": str(log_path), "S1_BRIDGE": str(bridge),
                "S1_PROVIDER_COMMAND": "/bin/true", "S1_PROVIDER_ARG": "-",
                "S1_PROVIDER_EXTENSION": ".go",
            }
            request = {"jsonrpc": "2.0", "id": 1, "method": "tools/call", "params": {
                "name": "lsp_definition", "arguments": {
                    "workspace": str(workspace), "file": str(workspace / "main.go"),
                    "line": 8, "column": 9,
                },
            }}
            completed = subprocess.run(
                ["python3", str(BASE / "s1_mcp_server.py")], input=json.dumps(request) + "\n",
                env=env, text=True, capture_output=True, timeout=10, check=True,
            )
            result = json.loads(completed.stdout)["result"]["structuredContent"]
            self.assertEqual(result["status"], "ok")
            self.assertEqual(result["locations"][0]["file"], "main.go")

    def test_grade_accepts_checked_authority_without_punctuation(self) -> None:
        runner = load_runner()
        task = {
            "oracle": {"targets": [{"file": "main.go", "line": 3, "symbol": "add"}]},
        }
        result = runner.grade(task, "batched_context", {
            "answer_status": "ok",
            "authority": "local_checkout (worktree local:x)",
            "targets": [{"file": "main.go", "line": 3, "symbol": "add"}],
        })
        self.assertTrue(result["task_success"])
        self.assertTrue(result["exact_target_correctness"])

    def test_grade_requires_lsp_arms_to_preserve_injected_typed_failure(self) -> None:
        runner = load_runner()
        task = {
            "oracle": {"targets": [{"file": "main.go", "line": 3, "symbol": "add"}]},
            "failure_overlay": {"expected_status": "unavailable"},
        }
        result = runner.grade(task, "batched_context", {
            "answer_status": "unavailable", "authority": "local_checkout:.", "targets": [],
        }, failure_active=True)
        self.assertTrue(result["task_success"])
        self.assertTrue(result["typed_failure_preserved"])
        self.assertIsNone(result["exact_target_correctness"])
        self.assertEqual(result["false_current_results"], 0)

        false_current = runner.grade(task, "location_only", {
            "answer_status": "ok", "authority": "local_checkout:.",
            "targets": [{"file": "main.go", "line": 3, "symbol": "add"}],
        }, failure_active=True)
        self.assertFalse(false_current["task_success"])
        self.assertEqual(false_current["false_current_results"], 1)

        production = runner.grade(task, "production", {
            "answer_status": "ok", "authority": "local_checkout:.",
            "targets": [{"file": "main.go", "line": 3, "symbol": "add"}],
        })
        self.assertTrue(production["task_success"])
        self.assertEqual(production["expected_behavior"], "exact_targets")

    def test_failure_suite_is_separate_from_paired_value_plan(self) -> None:
        runner = load_runner()
        manifest = json.loads((BASE / "s1-task-manifest.json").read_text())
        primary = runner.arm_plan(manifest["tasks"], 41904)
        failure = [
            cell for cell in runner.arm_plan(
                [task for task in manifest["tasks"] if task.get("failure_overlay")], 41904
            ) if cell[1] != "production"
        ]
        self.assertEqual(len(primary), 135)
        self.assertEqual(len(failure), 12)
        self.assertTrue(all(task.get("failure_overlay") for task, _ in failure))

    def test_summary_uses_complete_pairs_and_paired_intervals(self) -> None:
        summarizer = load_summarizer()
        contract = json.loads((BASE / "s1-experiment-contract.json").read_text())
        rows = []
        for task_id, semantic in (("s01", True), ("c01", False)):
            for arm, success, calls, wall in (
                ("production", True, 3, 10.0),
                ("location_only", True, 2, 9.0),
                ("batched_context", True, 1, 5.0),
            ):
                rows.append({
                    "task_id": task_id, "arm": arm, "semantic_eligible": semantic,
                    "infrastructure_failure": False, "cell_eligible": True,
                    "grade": {
                        "task_success": success, "exact_target_correctness": True,
                        "authority_cited": True, "false_empty_count": 0,
                        "stale_result_count": 0, "false_current_results": 0,
                    },
                    "wall_seconds": wall, "agent_turns": 1, "tool_calls": calls,
                    "usage": {"input_tokens": 1000 if arm == "production" else 500,
                              "output_tokens": 10},
                    "measurement": {
                        "preparation_bytes": 10, "tool_input_bytes": 20,
                        "tool_output_bytes": 30,
                    },
                    "candidate_used_before_decisive_edit": arm == "batched_context",
                })
        summary = summarizer.summarize({
            "run_id": "test", "study_kind": "paired_value",
            "claim_status": "calibration_only", "cells": rows,
        }, contract)
        semantic = summary["paired"]["semantic"]
        self.assertEqual(semantic["complete_pairs"], 1)
        self.assertEqual(semantic["median_tool_call_reduction"]["estimate"], 2 / 3)
        self.assertEqual(semantic["median_wall_time_reduction"]["estimate"], 0.5)
        self.assertEqual(summary["candidate_adoption"], {"rate": 1.0, "denominator": 1})
        self.assertEqual(summary["promotion_decision"], "incomplete")

    def test_cold_start_aggregate_keeps_full_denominator_and_reference_quality(self) -> None:
        probe = load_candidate_probe()
        trials = []
        for _ in range(20):
            trials.append({
                "available": True,
                "observation": {
                    "timed_out": False, "exit_code": 0,
                    "peak_process_tree_count": 3, "peak_process_tree_rss_kib": 4096,
                    "probe": {
                        "synchronized": True, "document_version": 1,
                        "provider_generation": 1, "definition_matched": True,
                        "reference_count": 3, "active_servers_after_query": 1,
                    },
                },
            })
        aggregate = probe.aggregate_provider("gopls", trials)
        self.assertEqual(aggregate["cold_start_attempts"], 20)
        self.assertEqual(aggregate["cold_start_success_rate"], 1.0)
        self.assertEqual(aggregate["reference_recall"], 1.0)
        self.assertEqual(aggregate["reference_false_positive_rate"], 0.0)
        self.assertEqual(aggregate["peak_process_tree_count"], 3)

    @mock.patch.object(Path, "read_text", new=historical_protected_text)
    def test_release_validator_accepts_historical_descendant_with_unchanged_semantic_surface(self) -> None:
        validator = load_release_validator()
        candidate = "474bd69954237fca249eb44e942caeab4270ad5e"
        candidate_tree = "e6ba59ceba5a40323b006e834ac28ef39a2abc46"
        head = subprocess.run(
            ["git", "rev-parse", "HEAD"], cwd=ROOT, check=True,
            capture_output=True, text=True,
        ).stdout.strip()
        checkout_src_tree = subprocess.run(
            ["git", "rev-parse", "HEAD:src"], cwd=ROOT, check=True,
            capture_output=True, text=True,
        ).stdout.strip()
        trials = [{} for _ in range(20)]
        report = {
            "schema_version": 1,
            "candidate_commit": candidate,
            "candidate_src_tree": candidate_tree,
            "source_commit": head,
            "checkout_src_tree": checkout_src_tree,
            "cold_starts_per_provider": 20,
            "providers": [
                {
                    "name": name, "available": True,
                    "cold_start_attempts": 20, "cold_start_successes": 20,
                    "reference_recall": 1.0,
                    "reference_false_positive_rate": 0.0,
                    "trials": trials,
                }
                for name in ("gopls", "pyright")
            ],
        }
        result = validator.validate(report, candidate, candidate_tree, 20)
        self.assertTrue(result["candidate_is_ancestor"])
        self.assertEqual(
            result["candidate_changed_src_paths"], list(validator.PROTECTED_PATHS)
        )
        self.assertEqual(result["changed_protected_paths"], [])
        self.assertEqual(result["release_candidate_errors"], [])
        self.assertTrue(result["release_candidate_matched"])

        report["providers"][0]["cold_start_attempts"] = 19
        result = validator.validate(report, candidate, candidate_tree, 20)
        self.assertIn(
            "gopls: cold-start denominator is incomplete",
            result["release_candidate_errors"],
        )

    def test_release_validator_rejects_protected_candidate_drift(self) -> None:
        validator = load_release_validator()
        earlier = "795631825e13e070b2d5d3061a3248b493f2b75b"
        earlier_tree = subprocess.run(
            ["git", "rev-parse", f"{earlier}:src"], cwd=ROOT, check=True,
            capture_output=True, text=True,
        ).stdout.strip()
        head = subprocess.run(
            ["git", "rev-parse", "HEAD"], cwd=ROOT, check=True,
            capture_output=True, text=True,
        ).stdout.strip()
        checkout_src_tree = subprocess.run(
            ["git", "rev-parse", "HEAD:src"], cwd=ROOT, check=True,
            capture_output=True, text=True,
        ).stdout.strip()
        report = {
            "schema_version": 1,
            "candidate_commit": earlier,
            "candidate_src_tree": earlier_tree,
            "source_commit": head,
            "checkout_src_tree": checkout_src_tree,
            "cold_starts_per_provider": 1,
            "providers": [
                {
                    "name": name, "available": True,
                    "cold_start_attempts": 1, "cold_start_successes": 1,
                    "reference_recall": 1.0,
                    "reference_false_positive_rate": 0.0,
                    "trials": [{}],
                }
                for name in ("gopls", "pyright")
            ],
        }
        result = validator.validate(report, earlier, earlier_tree, 1)
        self.assertIn(
            "src/modules/tools/lsp/lsp_context.c", result["changed_protected_paths"]
        )
        self.assertFalse(result["release_candidate_matched"])

    def test_release_build_matches_frozen_candidate(self) -> None:
        validator = load_release_validator()
        self.assertTrue(validator.build_files_match(
            "474bd69954237fca249eb44e942caeab4270ad5e"))

    def test_release_build_matches_with_postgres_library_directory(self) -> None:
        validator = load_release_validator()
        with tempfile.TemporaryDirectory() as directory:
            (Path(directory) / "libpq.pc").write_text(
                "Name: libpq\nDescription: frozen link-plan fixture\nVersion: 18.0\n"
                "Libs: -L/fixture/postgres/lib -lpq\n"
                "Cflags: -I/fixture/postgres/include\n")
            with mock.patch.dict(os.environ, {"PKG_CONFIG_PATH": directory}):
                self.assertTrue(validator.build_files_match(
                    "474bd69954237fca249eb44e942caeab4270ad5e"))

    def test_release_build_contract_tracks_flags_and_probe_dependencies(self) -> None:
        validator = load_release_validator()
        makefile = (ROOT / "src/Makefile").read_text()
        rules = (ROOT / "src/tests/Rules.mk").read_text()
        expected = validator.build_plan(makefile, rules)
        self.assertEqual(expected, validator.build_plan(
            makefile + "\nunrelated-memory-target:\n\t@echo memory\n", rules))
        self.assertNotEqual(expected, validator.build_plan(
            makefile + "\nC_FLAGS += -DS1_BUILD_DRIFT\n", rules))
        self.assertNotEqual(expected, validator.build_plan(makefile, rules.replace(
            "$(OBJDIR)/modules/tools/lsp/lsp_context.o \\\n", "", 1)))

    def test_release_validator_only_allows_exact_memory_integration(self) -> None:
        validator = load_release_validator()
        candidate = "474bd69954237fca249eb44e942caeab4270ad5e"
        for path, blocks in validator.REVIEWED_MEMORY_INTEGRATIONS.items():
            frozen = validator.git_output("show", f"{candidate}:{path}")
            current = historical_release_source(path)
            current = validator.host_integration_base(path, current) or current
            with self.subTest(path=path):
                self.assertTrue(validator.reviewed_memory_equivalent(path, frozen, current))
                # Both unrelated semantic drift and changes within the reviewed
                # memory blocks must require a new explicit integration review.
                self.assertIn("lsp", current)
                for drift in (
                    current.replace("lsp", "unreviewed_lsp", 1),
                    current.replace("store", "unreviewed_store", 1),
                    current + blocks[0]["release_text"],
                    current.replace(blocks[0]["release_text"], "", 1),
                ):
                    self.assertFalse(validator.reviewed_memory_equivalent(path, frozen, drift))
        self.assertFalse(validator.reviewed_memory_equivalent("src/tests/test_lsp.c", "same", "same"))

    def test_release_validator_refuses_cli_discriminator_accessor_drift(self) -> None:
        validator = load_release_validator()
        path = "src/modules/protocols/mcp/mcp_tools_extended.c"
        frozen = validator.git_output("show", f"474bd69954237fca249eb44e942caeab4270ad5e:{path}")
        current = historical_release_source(path)
        self.assertTrue(validator.reviewed_host_equivalent(path, frozen, current))
        block = next(row["release_text"] for row in validator.REVIEWED_HOST_INTEGRATIONS[path]
                     if "const char *mcp_family_discriminator(" in row["release_text"])
        for drift in (
            current.replace(block, block.replace('return "command";', 'return "action";'), 1),
            current.replace(block, "", 1),
            current + block,
        ):
            self.assertFalse(validator.reviewed_host_equivalent(path, frozen, drift))

    def test_release_validator_refuses_drift_in_tool_metadata_coverage(self) -> None:
        validator = load_release_validator()
        path = "src/tests/test_mcp_client_registry.c"
        frozen = validator.git_output("show", f"474bd69954237fca249eb44e942caeab4270ad5e:{path}")
        current = historical_release_source(path)
        self.assertTrue(validator.reviewed_host_equivalent(path, frozen, current))
        blocks = validator.REVIEWED_HOST_INTEGRATIONS[path]
        coverage = next(block["release_text"] for block in blocks
                        if "flat_metadata" in block["release_text"])
        for drift in (
            current.replace("assert(aimee_tool_metadata_valid(&metadata));", "assert(1);", 1),
            current.replace("flat_metadata = mcp_build_tools_list_flat()", "flat_metadata = cJSON_CreateArray()", 1),
            current.replace(coverage, "", 1),
            current + coverage,
        ):
            self.assertFalse(validator.reviewed_host_equivalent(path, frozen, drift))

    def test_release_validator_only_allows_exact_typed_graph_integration(self) -> None:
        validator = load_release_validator()
        candidate = "474bd69954237fca249eb44e942caeab4270ad5e"
        for path, blocks in validator.REVIEWED_TYPED_GRAPH_INTEGRATIONS.items():
            current = (ROOT / path).read_text()
            frozen = validator.git_output("show", f"{candidate}:{path}")
            self.assertTrue(validator.reviewed_host_equivalent(path, frozen, current))
            for block in blocks:
                release = block["release_text"]
                for drift in (current.replace(release, "", 1), current + release,
                              current.replace(release, release + "/* unreviewed */", 1),
                              current.replace("lsp", "unreviewed_lsp", 1)):
                    with self.subTest(path=path, block=release[:40]):
                        self.assertNotEqual(current, drift)
                        self.assertFalse(validator.reviewed_host_equivalent(path, frozen, drift))

    def test_release_validator_only_allows_exact_source_custody_integration(self) -> None:
        validator = load_release_validator()
        candidate = "474bd69954237fca249eb44e942caeab4270ad5e"
        for path, blocks in validator.REVIEWED_SOURCE_CUSTODY_INTEGRATIONS.items():
            current = historical_release_source(path)
            frozen = validator.git_output("show", f"{candidate}:{path}")
            self.assertTrue(validator.reviewed_host_equivalent(path, frozen, current))
            # Every new exact block must reverse to the previously reviewed
            # source, whose own frozen-candidate check still runs afterwards.
            original = validator.source_custody_integration_base(path, current)
            self.assertEqual(original.strip(), validator.git_output(
                "show", f"6157e7f3c:{path}"))
            for block in blocks:
                release = block["release_text"]
                for drift in (current.replace(release, "", 1), current + release,
                              current.replace(release, release + "/* unreviewed */", 1),
                              current.replace("lsp", "unreviewed_lsp", 1)):
                    with self.subTest(path=path, block=release[:40]):
                        self.assertNotEqual(current, drift)
                        self.assertFalse(validator.reviewed_host_equivalent(path, frozen, drift))

    def test_release_validator_only_allows_exact_host_integration(self) -> None:
        validator = load_release_validator()
        candidate = "474bd69954237fca249eb44e942caeab4270ad5e"
        for path, blocks in validator.REVIEWED_HOST_INTEGRATIONS.items():
            frozen = validator.git_output("show", f"{candidate}:{path}")
            current = historical_release_source(path)
            with self.subTest(path=path):
                self.assertTrue(validator.reviewed_host_equivalent(path, frozen, current))
                # Exact dispatch/catalog changes do not permit semantic drift,
                # removed assertions, duplicate blocks or edits to their bodies.
                # The config stub's only reviewed change is the ring rename, so
                # its drifts edit a stub body and a renamed result instead.
                stub = path.endswith("/config_module_stub.c")
                for drift in (
                    current.replace("return -1;", "return 0;", 1)
                    if stub else current.replace("lsp", "unreviewed_lsp", 1),
                    current + blocks[0]["release_text"],
                    current.replace(blocks[0]["release_text"], "", 1),
                    current.replace("*result = OURO_MODULE_CALL_OK;",
                                    "*result = OURO_MODULE_CALL_INVALID_REQUEST;", 1)
                    if stub else
                    current.replace("git_push", "git_status", 1)
                    if "test_mcp" in path else
                    current.replace('{"lsp_context",', '{"lsp_context_drift",', 1)
                    if path.endswith("server_mcp_call_table.c") else
                    current.replace("if (!declared)", "if (0)", 1)
                    if path.endswith("/mcp_tools.c") else
                    current.replace('"git_%s"', '"%s"', 1),
                ):
                    self.assertNotEqual(current, drift)
                    self.assertFalse(validator.reviewed_host_equivalent(path, frozen, drift))
        self.assertFalse(validator.reviewed_host_equivalent("src/tests/test_lsp.c", "same", "same"))

    def test_release_validator_rejects_native_verification_dispatch_drift(self) -> None:
        validator = load_release_validator()
        path = "src/server/server_mcp_call_table.c"
        frozen = validator.git_output("show", f"474bd69954237fca249eb44e942caeab4270ad5e:{path}")
        current = historical_release_source(path)
        self.assertTrue(validator.reviewed_host_equivalent(path, frozen, current))
        wrapper = next(block["release_text"] for block in validator.REVIEWED_HOST_INTEGRATIONS[path]
                       if block["release_text"].startswith("static cJSON *mcph_git_verify("))
        row = '    {"git_verify", mcph_git_verify, "core,current_code"},\n'
        for drift in (
            current.replace('mcp_git_run_tool("git_verify", args, c->sid)',
                            'mcp_git_run_tool("git_status", args, c->sid)', 1),
            current.replace("const char *cwd = run_cmd_get_cwd();",
                            'const char *cwd = "/unreviewed";', 1),
            current.replace(wrapper, "", 1),
            current + wrapper,
            current.replace(row, "", 1),
            current + row,
            current.replace(row, row.replace('"core,current_code"', 'NULL'), 1),
        ):
            self.assertNotEqual(current, drift)
            self.assertFalse(validator.reviewed_host_equivalent(path, frozen, drift))

    def test_release_validator_rejects_verifier_role_membership_drift(self) -> None:
        validator = load_release_validator()
        path = "src/server/server_mcp_call_table.c"
        current = historical_release_source(path)
        frozen = validator.git_output("show", f"474bd69954237fca249eb44e942caeab4270ad5e:{path}")
        blocks = [block for block in validator.REVIEWED_HOST_INTEGRATIONS[path]
                  if "canonical-git-role-membership:" in block.get("review", "")]
        self.assertEqual(len(blocks), 1)
        release, prior = blocks[0]["release_text"], blocks[0]["frozen_text"]
        self.assertEqual(current.count(release), 1)
        original = validator.source_custody_integration_base(path, current)
        for block in validator.REVIEWED_HOST_INTEGRATIONS[path]:
            if "canonical-native-project-dispatch:" in block.get("review", ""):
                self.assertEqual(original.count(block["release_text"]), 1)
                original = original.replace(block["release_text"], block["frozen_text"], 1)
        self.assertEqual(original.replace(release, prior, 1), subprocess.run(
            ["git", "show", f"5780aa09a92d86e89412ecea0a714b8088efaaca:{path}"],
            cwd=ROOT, check=True, capture_output=True, text=True).stdout)
        self.assertTrue(validator.reviewed_host_equivalent(path, frozen, current))
        for drift in (current.replace(release, "", 1), current + release,
                      current.replace(release, prior, 1),
                      current.replace(release, release.replace("core,current_code",
                                                              "core,current_code,git_write"), 1)):
            self.assertNotEqual(current, drift)
            self.assertFalse(validator.reviewed_host_equivalent(path, frozen, drift))

    def test_release_validator_rejects_canonical_session_search_drift(self) -> None:
        validator = load_release_validator()
        candidate = "474bd69954237fca249eb44e942caeab4270ad5e"
        baseline = "1ec815d36ae628a51d6a551264f9a1dc19ef13e9"
        for path in ("src/server/server_mcp_call_table.c",
                     "src/tests/test_mcp_client_registry.c"):
            current = historical_release_source(path)
            frozen = validator.git_output("show", f"{candidate}:{path}")
            blocks = [block for block in validator.REVIEWED_HOST_INTEGRATIONS[path]
                      if "canonical-session-search:" in block.get("review", "")]
            self.assertEqual(len(blocks), 1 if "server_mcp" in path else 4)
            # Prove these exact changes restore the reviewed host source before
            # any pre-existing host or frozen memory normalization is applied.
            original = validator.source_custody_integration_base(path, current)
            # Normalize the separately reviewed later native callback extraction,
            # role membership and gateway retirement first; search must still
            # restore its own base.
            for block in validator.REVIEWED_HOST_INTEGRATIONS[path]:
                if ("canonical-git-role-membership:" in block.get("review", "") or
                        "canonical-native-project-dispatch:" in block.get("review", "") or
                        "retired-delegate-reply:" in block.get("review", "") or
                        "gateway-retirement:" in block.get("review", "")):
                    self.assertEqual(original.count(block["release_text"]), 1)
                    original = original.replace(block["release_text"], block["frozen_text"], 1)
            for block in blocks:
                self.assertEqual(original.count(block["release_text"]), 1)
                original = original.replace(block["release_text"], block["frozen_text"], 1)
            self.assertEqual(original, subprocess.run(
                ["git", "show", f"{baseline}:{path}"], cwd=ROOT, check=True,
                capture_output=True, text=True).stdout)
            self.assertTrue(validator.reviewed_host_equivalent(path, frozen, current))
            # In particular, the adapter cannot regress to UID-only authority,
            # duplicate forged principals cannot pass, and the reviewed schema
            # cannot silently lose its explicit canonical view selectors.
            semantic_drift = (
                current.replace("c->conn->vault_principal[0]", "0", 1),
            ) if "server_mcp" in path else (
                current.replace("assert(count == 1);", "assert(count >= 1);", 1),
                current.replace("limit,offset,query", "limit,query", 1),
                current.replace("authenticated-actor", "foreign-actor", 1),
            )
            for drift in semantic_drift:
                self.assertNotEqual(current, drift)
                self.assertFalse(validator.reviewed_host_equivalent(path, frozen, drift))
            for block in blocks:
                release = block["release_text"]
                for label, drift in (
                    ("changed", current.replace(release, "/* unreviewed search change */\n" +
                                                release[1:], 1)),
                    ("removed", current.replace(release, "", 1)),
                    ("duplicated", current + release),
                ):
                    with self.subTest(path=path, delta=release[:70], drift=label):
                        self.assertNotEqual(current, drift)
                        self.assertFalse(validator.reviewed_host_equivalent(path, frozen, drift))

    def test_release_validator_pins_retired_delegate_reply(self) -> None:
        validator = load_release_validator()
        candidate = "474bd69954237fca249eb44e942caeab4270ad5e"
        for path in ("src/modules/protocols/mcp/mcp_tools.c",
                     "src/tests/test_mcp_client_registry.c"):
            current = historical_release_source(path)
            frozen = validator.git_output("show", f"{candidate}:{path}")
            self.assertTrue(validator.reviewed_host_equivalent(path, frozen, current))
            for row in validator.REVIEWED_HOST_INTEGRATIONS[path]:
                if "retired-delegate-reply:" not in row.get("review", ""):
                    continue
                release = row["release_text"]
                for drift in (current.replace(release, "", 1), current + release,
                              current.replace(release, row["frozen_text"], 1)):
                    self.assertNotEqual(current, drift)
                    self.assertFalse(validator.reviewed_host_equivalent(path, frozen, drift))

    def test_release_validator_rejects_native_project_dispatch_drift(self) -> None:
        validator = load_release_validator()
        path = "src/server/server_mcp_call_table.c"
        frozen = validator.git_output("show", f"474bd69954237fca249eb44e942caeab4270ad5e:{path}")
        current = historical_release_source(path)
        blocks = [block for block in validator.REVIEWED_HOST_INTEGRATIONS[path]
                  if "canonical-native-project-dispatch:" in block.get("review", "")]
        self.assertEqual(len(blocks), 2)
        self.assertEqual(validator.REVIEWED_HOST_INTEGRATIONS[path][:2], blocks)
        original = validator.source_custody_integration_base(path, current)
        for block in blocks:
            self.assertEqual(original.count(block["release_text"]), 1)
            original = original.replace(block["release_text"], block["frozen_text"], 1)
        self.assertEqual(original, subprocess.run(
            ["git", "show", f"4eeee289ed3dd636de1664db4f63fe52d9fa6a86:{path}"], cwd=ROOT, check=True,
            capture_output=True, text=True).stdout)
        self.assertTrue(validator.reviewed_host_equivalent(path, frozen, current))

        # The new callback identity, advert body and LSP dispatch remain exact.
        # Restoring only an old wrapper (even its original body) is not reviewed.
        for drift in (
            current.replace("agent_tools_set_mcp_provider(server_mcp_native_call,",
                            "agent_tools_set_mcp_provider(unreviewed_native_call,", 1),
            current.replace("agent_tools_set_mcp_provider(server_mcp_native_call,",
                            "agent_tools_set_mcp_provider(mcp_native_call,", 1),
            current.replace("   return found;\n", "   return NULL;\n", 1),
            current.replace('{"lsp_context",', '{"lsp_context_drift",', 1),
            current.replace(blocks[0]["release_text"], blocks[0]["frozen_text"], 1),
            current.replace(blocks[0]["release_text"], blocks[0]["frozen_text"].replace(
                "   return fn(&c);\n", "   return NULL;\n", 1), 1),
        ):
            self.assertNotEqual(current, drift)
            self.assertFalse(validator.reviewed_host_equivalent(path, frozen, drift))
        for block in blocks:
            release = block["release_text"]
            for drift in (current + release, current.replace(release, "", 1),
                          current.replace(release, release + "/* unreviewed body */\n", 1)):
                self.assertNotEqual(current, drift)
                self.assertFalse(validator.reviewed_host_equivalent(path, frozen, drift))

    def test_release_validator_only_allows_exact_reviewed_build_additions(self) -> None:
        validator = load_release_validator()
        for path, integrations in validator.REVIEWED_BUILD_INTEGRATIONS.items():
            for release_text, frozen_text in integrations:
                with self.subTest(path=path):
                    prefix = "C_FLAGS = -O2\n"
                    suffix = "\nprobe: lsp_context.o\n\t$(CC) -o $@ $^\n"
                    frozen = prefix + frozen_text + suffix
                    current = prefix + release_text + suffix
                    self.assertTrue(validator.reviewed_build_equivalent(path, frozen, current))
                    for drift in (
                        current.replace("lsp_context.o", "unreviewed.o"),
                        current.replace("-O2", "-DNO_LSP"),
                        current.replace("$(CC) -o $@ $^", "true"),
                        current + release_text,
                        current.replace("cli_proxy.c", "unreviewed.c")
                        if path.endswith("Makefile") else current.replace(" -v", " || true"),
                    ):
                        self.assertFalse(validator.reviewed_build_equivalent(path, frozen, drift))
        self.assertFalse(validator.reviewed_build_equivalent("src/tests/test_lsp.c", "same", "same"))


if __name__ == "__main__":
    unittest.main()
