#!/usr/bin/env python3
"""Unit tests for scripts/filter_pg_unit_tests.py."""

from __future__ import annotations

import importlib.util
from pathlib import Path
import unittest

REPO_ROOT = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location(
    "filter_pg_unit_tests", REPO_ROOT / "scripts/filter_pg_unit_tests.py"
)
assert SPEC and SPEC.loader
mod = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(mod)


class FilterPgUnitTestsTest(unittest.TestCase):
    def test_selects_only_db_linked_targets_and_shards(self) -> None:
        rules = """
$(TESTPREFIX)/unit-test-pure: $(OBJDIR)/tests/test_pure.o $(OBJDIR)/cJSON.o
\t$(TESTLINK_MIN) -o $@ $^ $(L_MINIMAL)

$(TESTPREFIX)/unit-test-kb-foo: $(OBJDIR)/tests/test_kb_foo.o $(TEST_CORE_OBJS)
\t$(TESTLINK) -o $@ $^ $(TEST_L_FLAGS)

$(TESTPREFIX)/unit-test-pg-bar: $(OBJDIR)/tests/test_pg_bar.o $(OBJDIR)/kb_store/db_postgres.o
\t$(TESTLINK) -o $@ $^ $(PQ_LIB)
"""
        targets = [
            "build/obj/tests/unit-test-pure",
            "build/obj/tests/unit-test-kb-foo",
            "build/obj/tests/unit-test-pg-bar",
        ]
        selected = mod.pg_relevant_targets(rules, targets)
        self.assertEqual(
            selected,
            [
                "build/obj/tests/unit-test-kb-foo",
                "build/obj/tests/unit-test-pg-bar",
            ],
        )
        self.assertEqual(mod.shard_targets(selected, 2, 0), ["build/obj/tests/unit-test-kb-foo"])
        self.assertEqual(mod.shard_targets(selected, 2, 1), ["build/obj/tests/unit-test-pg-bar"])

    def test_real_rules_mk_reduces_pg_pool_significantly(self) -> None:
        rules = (REPO_ROOT / "src/tests/Rules.mk").read_text()
        all_targets = [f"build/obj/tests/{m.group(1)}" for m in mod.RULE_RE.finditer(rules)]
        selected = mod.pg_relevant_targets(rules, all_targets)
        self.assertGreater(len(selected), 150)
        self.assertLess(len(selected), len(all_targets) // 2)


if __name__ == "__main__":
    unittest.main()
