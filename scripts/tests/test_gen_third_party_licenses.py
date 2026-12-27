"""Tests for the third-party notice generator."""

from __future__ import annotations

import sys
import tempfile
import unittest
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import gen_third_party_licenses as notices  # noqa: E402


class FetchedNoticeTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.deps = [Path(temp.name) / "a", Path(temp.name) / "b"]
        for deps in self.deps:
            (deps / "x-src").mkdir(parents=True)

    def test_a_source_file_contributes_its_first_comment(self):
        (self.deps[0] / "x-src" / "x.h").write_text("/* Grant.  \n*/\n#pragma once\n", encoding="utf-8")
        self.assertEqual(notices.fetched_text("x-src/x.h", self.deps), "Grant.")

    def test_missing_and_conflicting_texts_fail(self):
        with self.assertRaises(FileNotFoundError):
            notices.fetched_text("x-src/LICENSE", self.deps)
        for index, deps in enumerate(self.deps):
            (deps / "x-src" / "LICENSE").write_text(f"version {index}", encoding="utf-8")
        with self.assertRaises(ValueError):
            notices.fetched_text("x-src/LICENSE", self.deps)

    def test_the_committed_file_has_every_fetched_library(self):
        text = (notices.ROOT / "THIRD_PARTY_LICENSES.md").read_text(encoding="utf-8")
        for name in notices.FETCHED:
            self.assertIn(f"\n## {name}\n", text)


if __name__ == "__main__":
    unittest.main()
