"""Tests for sample packaging."""

from __future__ import annotations

import re
import sys
import tempfile
import unittest
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import _common  # noqa: E402
import package_release  # noqa: E402


class PackageContentTests(unittest.TestCase):
    def test_each_sample_owns_the_content_directory_its_cmake_stages(self):
        for target, content in _common.SAMPLE_CONTENT.items():
            sample = target.removeprefix("mosaic_")
            cmake = (_common.ROOT / "examples" / sample / "CMakeLists.txt").read_text(
                encoding="utf-8"
            )
            self.assertIn(f"add_executable({target}", cmake)
            staged = set(re.findall(r"bin/content/(\w+)/", cmake)) - {"mods"}
            self.assertEqual(staged, {content} if content else set(), target)
            self.assertEqual(
                "bin/content/mods" in cmake, target in package_release.SAMPLES_WITH_MODS
            )

    def test_packages_only_the_engine_pack_and_the_samples_own_content(self):
        with tempfile.TemporaryDirectory() as tmp:
            source, destination = Path(tmp) / "bin", Path(tmp) / "package"
            for relative in (
                "mosaic_hello_2d",
                "content/engine/pack.json",
                "content/hello_2d/pack.json",
                "content/hello_2d/shader.d",
                "content/hello_3d/pack.json",
            ):
                (source / relative).parent.mkdir(parents=True, exist_ok=True)
                (source / relative).write_bytes(b"x")
            destination.mkdir()
            inputs = package_release.package_inputs(source, "mosaic_hello_2d", "")
            package_release.copy_inputs(source, destination, inputs)
            packaged = sorted(
                path.relative_to(destination).as_posix()
                for path in destination.rglob("*")
                if path.is_file()
            )
        self.assertEqual(
            packaged,
            ["content/engine/pack.json", "content/hello_2d/pack.json", "mosaic_hello_2d"],
        )


if __name__ == "__main__":
    unittest.main()
