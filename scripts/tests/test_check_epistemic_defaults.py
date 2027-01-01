#!/usr/bin/env python3
import sys
from pathlib import Path
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import check_epistemic_defaults as guard  # noqa: E402


class TestCheckEpistemicDefaults(unittest.TestCase):
    def test_flags_silent_complete_true_default(self):
        findings = guard.scan_text("sample.go", "complete := true\n")
        self.assertEqual(len(findings), 1)
        self.assertEqual(findings[0]["rule"], "completeness-default-true")

    def test_allows_explicit_coverage_enum_and_reasoned_exemption(self):
        sample = (
            "coverage := CoverageUnknown\n"
            "complete := true // epistemic-default-ok: bounded finite array fully walked\n"
            "// complete := true in comment is ignored\n"
        )
        findings = guard.scan_text("sample.go", sample)
        self.assertEqual(findings, [])


if __name__ == "__main__":
    unittest.main()
