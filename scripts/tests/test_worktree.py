"""Regression tests for isolated worktrees."""

from __future__ import annotations

import contextlib
import io
import sys
import tempfile
import unittest
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import _common  # noqa: E402
import worktree  # noqa: E402


class WorktreeHelperTests(unittest.TestCase):
    def test_slot_name_validation(self):
        self.assertEqual(worktree.validate_slot_name("session-1"), "session-1")
        for invalid in ("", "../escape", "a/b", "a\\b", ".hidden"):
            with self.assertRaises(ValueError):
                worktree.validate_slot_name(invalid)

    def test_worktree_lifecycle_preserves_primary_vendor_libs(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp) / "repo"
            repo.mkdir()
            (repo / ".gitignore").write_text(
                "/out/\nengine/vendor/assimp/lib/\n", encoding="utf-8"
            )
            (repo / "README.md").write_text("# temp\n", encoding="utf-8")
            vendor_lib = repo / "engine/vendor/assimp/lib"
            vendor_lib.mkdir(parents=True)
            assimp_a = vendor_lib / "libassimp.a"
            assimp_a.write_text("stub-archive", encoding="utf-8")

            for cmd in (
                ["git", "init"],
                ["git", "config", "user.email", "test@example.com"],
                ["git", "config", "user.name", "Test"],
                ["git", "add", ".gitignore", "README.md"],
                ["git", "commit", "-m", "chore: initial"],
            ):
                res = _common.run_cmd(cmd, cwd=repo)
                self.assertTrue(res.ok, res.combined_output)

            ui = worktree.TerminalUI(compact=True)
            with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(
                io.StringIO()
            ):
                self.assertEqual(
                    worktree.cmd_ensure(
                        repo,
                        ui,
                        slot="session-1",
                        branch="feat/demo",
                        base="HEAD",
                        force=False,
                    ),
                    0,
                )
                wt_path = repo / "out/worktrees/session-1"
                self.assertTrue((wt_path / ".git").exists())
                self.assertTrue(
                    (wt_path / "engine/vendor/assimp/lib/libassimp.a").is_file()
                )

                # Dirty guard blocks accidental branch reset without --force.
                (wt_path / "README.md").write_text("# modified\n", encoding="utf-8")
                self.assertEqual(
                    worktree.cmd_ensure(
                        repo,
                        ui,
                        slot="session-1",
                        branch="feat/other",
                        base="HEAD",
                        force=False,
                    ),
                    1,
                )

                # Forced removal cleans up worktree without harming primary vendor library.
                self.assertEqual(
                    worktree.cmd_remove(repo, ui, slot="session-1", force=True), 0
                )
                self.assertFalse(wt_path.exists())
                self.assertFalse((repo / "out").exists())
                self.assertEqual(assimp_a.read_text(encoding="utf-8"), "stub-archive")


if __name__ == "__main__":
    unittest.main()
