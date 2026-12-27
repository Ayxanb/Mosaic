"""Tests for the CTest group coverage check."""

from __future__ import annotations

import fnmatch
import sys
import unittest
from pathlib import Path
from unittest.mock import patch

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import check_test_coverage  # noqa: E402

CASES = ["tests/test_a.cpp", "tests/test_a.cpp", "tests/test_b.cpp"]


def fake_count(_executable: str, *filters: str) -> int:
    selected = CASES
    for entry in filters:
        option, patterns = entry.split("=", 1)
        matches = [
            case for case in CASES if any(fnmatch.fnmatch(case, p) for p in patterns.split(","))
        ]
        if option == "--source-file-exclude":
            selected = [case for case in selected if case not in matches]
        else:
            selected = matches
    return len(selected)


@patch.object(check_test_coverage, "count_cases", fake_count)
class CoverageTests(unittest.TestCase):
    def errors(self, **groups: str) -> list[str]:
        return check_test_coverage.coverage_errors("mosaic_tests", groups)

    def test_accepts_a_partition(self):
        self.assertEqual(self.errors(a="*test_a.cpp", b="*test_b.cpp"), [])

    def test_reports_uncovered_cases(self):
        self.assertIn("1 test case(s) belong to no group", self.errors(a="*test_a.cpp"))

    def test_reports_cases_selected_twice(self):
        errors = self.errors(a="*test_a.cpp", b="*test_b.cpp,*test_a.cpp")
        self.assertEqual(len(errors), 1)
        self.assertIn("select 5 test cases but cover 3", errors[0])


class CountParsingTests(unittest.TestCase):
    def test_reads_the_doctest_count(self):
        result = check_test_coverage.subprocess.CompletedProcess(
            [], 0, "[doctest] unskipped test cases passing the current filters: 644\n", ""
        )
        with patch.object(check_test_coverage.subprocess, "run", return_value=result):
            self.assertEqual(check_test_coverage.count_cases("mosaic_tests"), 644)

    def test_rejects_output_without_a_count(self):
        result = check_test_coverage.subprocess.CompletedProcess([], 1, "", "crashed")
        with patch.object(check_test_coverage.subprocess, "run", return_value=result):
            with self.assertRaises(RuntimeError):
                check_test_coverage.count_cases("mosaic_tests")


if __name__ == "__main__":
    unittest.main()
