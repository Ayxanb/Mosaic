"""Regression tests for multi-session build locking, smart configure skip, preset alignment, and verify CLI."""

from __future__ import annotations

import contextlib
import io
import json
import os
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path
from unittest.mock import patch

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import _common  # noqa: E402
import verify  # noqa: E402


class MultiSessionCommonTests(unittest.TestCase):
    def test_default_jobs_leaves_cpu_headroom(self):
        with patch.dict(os.environ, {}, clear=False):
            os.environ.pop("MOSAIC_JOBS", None)
            os.environ.pop("CMAKE_BUILD_PARALLEL_LEVEL", None)
            with patch("os.cpu_count", return_value=8):
                self.assertEqual(_common.default_jobs(), 4)
            with patch("os.cpu_count", return_value=16):
                self.assertEqual(_common.default_jobs(), 6)
            with patch("os.cpu_count", return_value=2):
                self.assertEqual(_common.default_jobs(), 2)
        with patch.dict(os.environ, {"MOSAIC_JOBS": "3"}, clear=False):
            self.assertEqual(_common.default_jobs(), 3)

    def test_presets_match_cmake_presets_linkage_and_names(self):
        presets_path = _common.ROOT / "CMakePresets.json"
        data = json.loads(presets_path.read_text(encoding="utf-8"))
        cmake_presets = {entry["name"]: entry for entry in data["configurePresets"]}
        self.assertEqual(set(_common.PRESETS.keys()), set(cmake_presets.keys()))
        for name, info in _common.PRESETS.items():
            cache_vars = cmake_presets[name].get("cacheVariables", {})
            self.assertEqual(info.linkage, cache_vars.get("MOSAIC_LINK_MODE", "STATIC"))
            tests, entry = None, cmake_presets[name]
            while tests is None and entry:
                tests = entry.get("cacheVariables", {}).get("MOSAIC_BUILD_TESTS")
                entry = cmake_presets.get(entry.get("inherits", ""))
            self.assertEqual(info.has_tests, tests == "ON", name)
            self.assertNotIn("sample.exe", info.app_binary)
            self.assertNotEqual(info.app_binary, "sample")

    def test_needs_configure_tracks_preset_files_and_ninja(self):
        preset = _common.default_preset()
        self.assertIn(preset, _common.PRESETS)
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            presets_json = root / "CMakePresets.json"
            presets_json.write_text("{}", encoding="utf-8")
            self.assertTrue(_common.needs_configure(preset, root))

            build_dir = root / "build" / preset
            self.assertEqual(_common.preset_build_dir(preset, root), build_dir)
            build_dir.mkdir(parents=True)
            ninja_file = build_dir / "build.ninja"
            cache_file = build_dir / "CMakeCache.txt"
            ninja_file.write_text("# ninja\n", encoding="utf-8")
            cache_file.write_text("# cache\n", encoding="utf-8")

            now = time.time()
            os.utime(presets_json, (now - 20, now - 20))
            os.utime(ninja_file, (now - 10, now - 10))
            self.assertFalse(_common.needs_configure(preset, root))

            os.utime(presets_json, (now, now))
            self.assertTrue(_common.needs_configure(preset, root))

    def test_common_repo_root_resolves_linked_git_checkout(self):
        with tempfile.TemporaryDirectory() as tmp:
            primary = Path(tmp) / "repo"
            wt_git = primary / ".git" / "worktrees" / "session-1"
            wt_git.mkdir(parents=True)
            (wt_git / "commondir").write_text("../..\n", encoding="utf-8")

            wt_dir = primary / "build" / "linked-session"
            wt_dir.mkdir(parents=True)
            (wt_dir / ".git").write_text(
                f"gitdir: {wt_git.as_posix()}\n", encoding="utf-8"
            )

            self.assertEqual(_common.common_repo_root(wt_dir), primary.resolve())
            self.assertEqual(_common.common_repo_root(primary), primary)

    def test_cross_process_build_lock_blocks_and_exposes_holder_metadata(self):
        with tempfile.TemporaryDirectory() as tmp:
            lock_path = Path(tmp) / "build" / ".verify-build.lock"
            scripts_dir = Path(__file__).resolve().parents[1]
            holder_code = (
                "import sys, time; "
                f"sys.path.insert(0, {str(scripts_dir)!r}); "
                "import _common; "
                "from pathlib import Path; "
                f"lp = Path({str(lock_path)!r}); "
                "ctx = _common.acquire_build_lock(lp, metadata={'presets': ['win-mingw-debug']}); "
                "ctx.__enter__(); "
                "print('LOCKED', flush=True); "
                "sys.stdin.readline(); "
                "ctx.__exit__(None, None, None)"
            )
            proc = subprocess.Popen(
                [sys.executable, "-c", holder_code],
                stdin=subprocess.PIPE,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
            )
            try:
                line = proc.stdout.readline().strip()
                self.assertEqual(line, "LOCKED")

                seen_holders: list[dict[str, object]] = []
                with self.assertRaises(_common.BuildLockTimeoutError):
                    with _common.acquire_build_lock(
                        lock_path,
                        timeout=0.25,
                        poll_interval=0.05,
                        on_wait=seen_holders.append,
                    ):
                        pass

                self.assertEqual(len(seen_holders), 1)
                self.assertEqual(seen_holders[0].get("pid"), proc.pid)
                self.assertEqual(seen_holders[0].get("presets"), ["win-mingw-debug"])

                proc.stdin.write("release\n")
                proc.stdin.flush()
                proc.wait(timeout=5)

                # Once released by holder process, lock acquires immediately.
                with _common.acquire_build_lock(lock_path, timeout=1.0):
                    pass
            finally:
                if proc.poll() is None:
                    proc.kill()
                    proc.wait(timeout=5)
                if proc.stdin:
                    proc.stdin.close()
                if proc.stdout:
                    proc.stdout.close()
                if proc.stderr:
                    proc.stderr.close()


class VerifyCliBehaviorTests(unittest.TestCase):
    def test_skips_configure_when_preset_is_up_to_date_and_supports_test_regex(self):
        with tempfile.TemporaryDirectory() as tmp:
            preset = _common.default_preset()
            root = Path(tmp)
            (root / "CMakePresets.json").write_text("{}", encoding="utf-8")
            build_dir = root / "build" / preset
            build_dir.mkdir(parents=True)
            (build_dir / "build.ninja").write_text("# ninja\n", encoding="utf-8")
            (build_dir / "CMakeCache.txt").write_text("# cache\n", encoding="utf-8")
            now = time.time()
            os.utime(root / "CMakePresets.json", (now - 20, now - 20))
            os.utime(build_dir / "build.ninja", (now - 5, now - 5))

            executed_labels: list[tuple[str, list[str]]] = []

            def fake_run(self_runner, label, command):
                self_runner.total += 1
                executed_labels.append((label, list(command)))
                return True

            with patch.object(verify, "ROOT", root), patch.object(
                _common, "ROOT", root
            ), patch.object(verify.Runner, "run", fake_run), patch.object(
                sys,
                "argv",
                ["verify.py", "--skip-checks", "--test-regex", "ecs", "--compact"],
            ), contextlib.redirect_stdout(
                io.StringIO()
            ), contextlib.redirect_stderr(
                io.StringIO()
            ):
                rc = verify.main()

            self.assertEqual(rc, 0)
            labels = [lbl for lbl, _ in executed_labels]
            self.assertEqual(labels, [f"{preset}/build", f"{preset}/test"])
            test_cmd = dict(executed_labels)[f"{preset}/test"]
            self.assertIn("-R", test_cmd)
            self.assertIn("ecs", test_cmd)


if __name__ == "__main__":
    unittest.main()
