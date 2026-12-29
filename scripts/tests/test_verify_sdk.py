"""Tests for the SDK consumer verification script."""

from __future__ import annotations

import re
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import verify_sdk  # noqa: E402


class VerifySdkTests(unittest.TestCase):
    def test_every_consumer_is_in_the_repository(self):
        for name in verify_sdk.CONSUMERS:
            self.assertTrue((verify_sdk.consumer_source(name) / "CMakeLists.txt").is_file(), name)
        on_disk = {path.name for path in verify_sdk.CONSUMERS_DIR.iterdir() if path.is_dir()}
        expected_in_dir = set(verify_sdk.CONSUMERS) - set(verify_sdk.CONSUMER_SOURCES)
        self.assertEqual(on_disk, expected_in_dir)

    def test_a_stage_has_no_pkgconfig_files_of_dependencies(self):
        def install(*args):
            pkgconfig = Path(args[-1]) / "lib" / "pkgconfig"
            pkgconfig.mkdir(parents=True)
            (pkgconfig / "sdl3.pc").write_bytes(b"")
            (pkgconfig.parent / "libmosaic_base.a").write_bytes(b"")

        with tempfile.TemporaryDirectory() as tmp:
            stage = Path(tmp) / "stage"
            with mock.patch.object(verify_sdk, "run", install):
                verify_sdk.install_stage(Path("build"), stage)
            self.assertFalse((stage / "lib" / "pkgconfig").exists())
            self.assertTrue((stage / "lib" / "libmosaic_base.a").exists())

    def test_install_rules_delete_nothing_from_the_prefix(self):
        root = verify_sdk.ROOT
        deleting = re.compile(r"install\s*\(\s*(?:CODE|SCRIPT)\b[^)]*\bREMOVE", re.IGNORECASE)
        for path in (
            root / "CMakeLists.txt",
            *root.glob("cmake/**/*.cmake"),
            *root.glob("engine/**/CMakeLists.txt"),
        ):
            self.assertNotRegex(path.read_text(encoding="utf-8", errors="replace"), deleting, path)

    def test_consumers_follow_the_installed_features(self):
        with tempfile.TemporaryDirectory() as tmp:
            config = Path(tmp) / "lib" / "cmake" / "Mosaic" / "MosaicConfig.cmake"
            config.parent.mkdir(parents=True)
            config.write_text(
                "set(MOSAIC_ENABLE_GFX OFF)\nset(MOSAIC_ENABLE_PHYSICS ON)\n"
                "set(MOSAIC_ENABLE_AUDIO ON)\n",
                encoding="utf-8",
            )
            features = verify_sdk.installed_features(Path(tmp))
        self.assertEqual(features, {"PHYSICS", "AUDIO"})
        self.assertEqual(
            verify_sdk.select_consumers(features, has_cook=True),
            ["headless", "physics", "audio", "mosaic-starter"],
        )

    def test_a_consumer_finds_the_dlls_of_a_shared_sdk(self):
        with tempfile.TemporaryDirectory() as tmp:
            probe = "import os, sys; sys.exit(os.environ['PATH'].split(os.pathsep)[0] != sys.argv[1])"
            verify_sdk.run(sys.executable, "-c", probe, tmp, path_prefix=tmp)

    def test_a_picture_of_one_color_is_blank(self):
        black = verify_sdk.Image(2, 2, 3, bytes(12))
        self.assertTrue(verify_sdk.is_blank(black))
        self.assertFalse(verify_sdk.is_blank(black._replace(pixels=bytes(11) + b"\x01")))

    def test_shader_consumer_needs_the_cook_tool(self):
        features = {"GFX", "GFX_3D", "SLANG_SHADERS"}
        self.assertIn("gfx_3d", verify_sdk.select_consumers(features, has_cook=True))
        self.assertNotIn("gfx_3d", verify_sdk.select_consumers(features, has_cook=False))

    def test_consumers_use_the_toolchain_of_the_sdk_build(self):
        with tempfile.TemporaryDirectory() as tmp:
            build = Path(tmp)
            (build / "CMakeCache.txt").write_text(
                "CMAKE_CXX_COMPILER:STRING=clang++\nCMAKE_BUILD_TYPE:STRING=Debug\n"
                "MOSAIC_SLANGC_EXECUTABLE:FILEPATH=\n",
                encoding="utf-8",
            )
            slangc = build / "_deps" / "slang-1.0" / "bin" / "slangc"
            slangc.parent.mkdir(parents=True)
            slangc.write_bytes(b"")
            args = verify_sdk.toolchain_args(build)
        self.assertEqual(
            args,
            [
                "-DCMAKE_CXX_COMPILER=clang++",
                "-DCMAKE_BUILD_TYPE=Debug",
                f"-DMOSAIC_SLANGC_EXECUTABLE={slangc.as_posix()}",
            ],
        )

    def test_audit_sdk_layout_accepts_clean_static_and_shared(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "lib" / "cmake" / "Mosaic").mkdir(parents=True)
            (root / "lib" / "cmake" / "Mosaic" / "MosaicTargets.cmake").write_text(
                "add_library(mosaic::base STATIC IMPORTED)\n", encoding="utf-8"
            )
            (root / "lib" / "libmosaic_base.a").write_bytes(b"")
            (root / "include" / "SDL3").mkdir(parents=True)
            self.assertEqual(verify_sdk.audit_sdk_layout(root), [])

            (root / "include" / "SDL3").rmdir()
            (root / "bin").mkdir()
            (root / "bin" / "libmosaic_base.dll").write_bytes(b"")
            (root / "lib" / "libmosaic_base.dll.a").write_bytes(b"")
            self.assertEqual(verify_sdk.audit_sdk_layout(root), [])

    def test_audit_sdk_layout_catches_leaks(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "lib" / "pkgconfig").mkdir(parents=True)
            (root / "lib" / "cmake" / "Mosaic").mkdir(parents=True)
            (root / "lib" / "cmake" / "Mosaic" / "MosaicTargets.cmake").write_text(
                "target_link_libraries(x vendor::jolt)\n", encoding="utf-8"
            )
            (root / "include" / "assimp").mkdir(parents=True)
            (root / "include" / "SDL3").mkdir(parents=True)
            (root / "bin").mkdir()
            (root / "bin" / "libmosaic_base.dll").write_bytes(b"")
            (root / "lib" / "libmosaic_world.dll.a").write_bytes(b"")
            (root / "lib" / "libassimp.a").write_bytes(b"")
            (root / "lib" / "libzlibstaticd.a").write_bytes(b"")

            joined = "\n".join(verify_sdk.audit_sdk_layout(root))
            self.assertIn("pkgconfig", joined)
            self.assertIn("include/assimp", joined)
            self.assertIn("include/SDL3", joined)
            self.assertIn("mosaic_world", joined)
            self.assertIn("vendor::", joined)
            self.assertIn("libassimp.a", joined)
            self.assertIn("libzlibstaticd.a", joined)


if __name__ == "__main__":
    unittest.main()
