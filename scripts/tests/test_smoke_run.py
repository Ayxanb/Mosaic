"""Tests for the sample runner."""

from __future__ import annotations

import subprocess
import sys
import unittest
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import smoke_run  # noqa: E402


class MemoryGrowthTests(unittest.TestCase):
    def test_start_up_is_not_growth(self):
        self.assertEqual(smoke_run.memory_growth_mb([1.0, 50.0] + [100.0] * 18), 0.0)

    def test_a_steady_leak_is_growth(self):
        self.assertGreater(smoke_run.memory_growth_mb([float(i) for i in range(50)]), 25.0)

    def test_a_short_run_proves_nothing(self):
        with self.assertRaises(RuntimeError):
            smoke_run.memory_growth_mb([1.0] * 9)

    def test_memory_of_a_running_process_is_read(self):
        code = "data = bytearray(b'x' * 40_000_000); print(flush=True); input()"
        with subprocess.Popen(
            [sys.executable, "-c", code], stdin=subprocess.PIPE, stdout=subprocess.PIPE
        ) as child:
            child.stdout.readline()
            used = smoke_run.private_memory_mb(child)
            child.communicate(b"\n")
        self.assertGreater(used, 38.0)
        self.assertIsNone(smoke_run.private_memory_mb(child))


if __name__ == "__main__":
    unittest.main()
