"""Tests of the setup script's decisions. Nothing is downloaded or installed."""

from __future__ import annotations

import contextlib
import hashlib
import io
import re
import sys
import tarfile
import tempfile
import unittest
import zipfile
from pathlib import Path
from unittest import mock

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import _common  # noqa: E402
import setup  # noqa: E402

RELEASE = {
    "mosaic-sdk-0.2.0-linux-x86_64-gcc-14.2.0-linux-vulkan-shipping.tar.gz": "linux",
    "mosaic-sdk-0.2.0-windows-x86_64-llvm-mingw-clang-20.1.2-win-mingw-shipping.zip": "windows",
    "SHA256SUMS.txt": "sums",
}


class RequestTests(unittest.TestCase):
    def test_only_the_api_of_github_gets_the_token(self):
        api = "https://api.github.com/repos/a/b/releases/latest"
        with mock.patch.dict(setup.os.environ, {"GITHUB_TOKEN": "t"}):
            request = setup.request_for(api)
            self.assertEqual(request.unredirected_hdrs.get("Authorization"), "Bearer t")
            self.assertNotIn("Authorization", request.headers)
            other = setup.request_for("https://github.com/a/b/releases/download/v1/x.zip")
            self.assertFalse(other.has_header("Authorization"))
        with mock.patch.dict(setup.os.environ):
            setup.os.environ.pop("GITHUB_TOKEN", None)
            self.assertFalse(setup.request_for(api).has_header("Authorization"))


class VersionTests(unittest.TestCase):
    def test_reads_the_version_of_each_tool(self):
        self.assertEqual(setup.version_of("cmake version 4.3.2\n\nCMake suite"), (4, 3, 2))
        self.assertEqual(setup.version_of("1.13.2"), (1, 13, 2))
        self.assertEqual(setup.version_of("git version 2.56.1.windows.2"), (2, 56, 1))
        self.assertEqual(setup.version_of("no number"), ())

    def test_clang_of_visual_studio_is_not_accepted(self):
        text = "clang version 20.1.2\nTarget: x86_64-{}\n"
        with mock.patch.object(setup, "output_of", return_value=text.format("pc-windows-msvc")):
            self.assertEqual(setup.clang_version("clang++"), ())
        with mock.patch.object(setup, "output_of", return_value=text.format("w64-windows-gnu")):
            self.assertEqual(setup.clang_version("clang++"), (20, 1, 2))

    def test_reads_vulkan_headers(self):
        with tempfile.TemporaryDirectory() as directory:
            include = Path(directory)
            self.assertEqual(setup.header_version(include), ())
            (include / "vulkan").mkdir()
            (include / "vulkan/vulkan_core.h").write_text(
                "#define VK_HEADER_VERSION 313\n#define VK_HEADER_VERSION_COMPLETE "
                "VK_MAKE_API_VERSION(0, 1, 4, VK_HEADER_VERSION)\n",
                encoding="utf-8",
            )
            self.assertEqual(setup.header_version(include), (1, 4, 313))
            self.assertLess(setup.header_version(include), setup.VULKAN_MINIMUM)

    def test_vulkan_minimum_is_that_of_cmake(self):
        text = (_common.ROOT / "cmake/deps/Vulkan.cmake").read_text(encoding="utf-8")
        found = re.search(r"set\(_mosaic_vulkan_version ([\d.]+)\)", text)
        self.assertEqual(setup.version_of(found[1]), setup.VULKAN_MINIMUM)

    def test_slang_is_that_of_cmake(self):
        text = (_common.ROOT / "cmake/deps/Slang.cmake").read_text(encoding="utf-8")
        self.assertIn(f'set(version "{setup.SLANG_VERSION}")', text)
        self.assertIn(f"set(hash {setup.SLANG.sha256})", text)

    def test_compiler_is_that_of_the_release_workflow(self):
        text = (_common.ROOT / ".github/workflows/release.yml").read_text(encoding="utf-8")
        tag = re.search(r'LLVM_MINGW_TAG: "(\d+)"', text)[1]
        self.assertEqual(setup.LLVM_MINGW.name, f"llvm-mingw-{tag}")


class DownloadTests(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        self.source = self.root / "source.bin"
        self.source.write_bytes(b"mosaic")
        self.enterContext(contextlib.redirect_stdout(io.StringIO()))

    def test_keeps_a_file_with_the_right_checksum(self):
        target = self.root / "new/target.bin"
        setup.fetch(self.source.as_uri(), target, hashlib.sha256(b"mosaic").hexdigest())
        self.assertEqual(target.read_bytes(), b"mosaic")

    def test_a_wrong_checksum_leaves_nothing(self):
        target = self.root / "target.bin"
        with self.assertRaisesRegex(setup.SetupError, "wrong checksum"):
            setup.fetch(self.source.as_uri(), target, "0" * 64)
        self.assertEqual(list(self.root.iterdir()), [self.source])

    def test_unpacks_with_and_without_a_top_directory(self):
        flat, nested = self.root / "flat.zip", self.root / "nested.tar.gz"
        with zipfile.ZipFile(flat, "w") as archive:
            archive.writestr("ninja.exe", "n")
        with tarfile.open(nested, "w:gz") as archive:
            info = tarfile.TarInfo("top/include/a.h")
            info.size = 6
            archive.addfile(info, io.BytesIO(b"mosaic"))
        setup.unpack(flat, self.root / "a b/ninja")
        setup.unpack(nested, self.root / "a b/headers")
        self.assertTrue((self.root / "a b/ninja/ninja.exe").is_file())
        self.assertTrue((self.root / "a b/headers/include/a.h").is_file())
        self.assertEqual(len(list((self.root / "a b").iterdir())), 2)


class OldTarfileTests(unittest.TestCase):
    """Python before 3.11.4 has no extraction filters."""

    def extract(self, member: tarfile.TarInfo) -> list[str]:
        with tempfile.TemporaryDirectory() as scratch:
            archive, out = Path(scratch) / "a.tar", Path(scratch) / "out"
            out.mkdir()
            with tarfile.open(archive, "w") as target:
                target.addfile(member, io.BytesIO(b"x" * member.size))
            filters = tarfile.data_filter
            del tarfile.data_filter
            try:
                with tarfile.open(archive) as source:
                    setup.package_sdk.extract_tar(source, out)
            finally:
                tarfile.data_filter = filters
            return [path.relative_to(out).as_posix() for path in out.rglob("*") if path.is_file()]

    def test_extracts_a_file(self):
        info = tarfile.TarInfo("top/a.h")
        info.size = 1
        self.assertEqual(self.extract(info), ["top/a.h"])

    def test_refuses_to_leave_the_directory(self):
        outside, link = tarfile.TarInfo("../a.h"), tarfile.TarInfo("top/link")
        link.type, link.linkname = tarfile.SYMTYPE, "../../a.h"
        for member in (outside, link):
            with self.assertRaises(setup.package_sdk.PackageError):
                self.extract(member)


class ReleaseTests(unittest.TestCase):
    def test_chooses_the_sdk_of_the_system(self):
        windows = setup.choose_asset(RELEASE, "windows", "AMD64")
        self.assertEqual((windows.version, windows.compiler), ("0.2.0", (20, 1, 2)))
        linux = setup.choose_asset(RELEASE, "linux", "x86_64")
        self.assertEqual((linux.url, linux.compiler), ("linux", (14, 2, 0)))
        self.assertIsNone(setup.choose_asset(RELEASE, "linux", "aarch64"))

    def test_reads_checksums(self):
        text = f"{'a' * 64}  one.zip\n{'b' * 64} *two.tar.gz\n"
        self.assertEqual(setup.parse_checksums(text), {"one.zip": "a" * 64, "two.tar.gz": "b" * 64})


class SystemTests(unittest.TestCase):
    def test_path_keeps_what_was_there(self):
        saved = r"%USERPROFILE%\bin;C:\Tools\\;D:\x"
        self.assertEqual(setup.merged_path(saved, [r"c:\tools"]), saved)
        self.assertEqual(setup.merged_path(saved, [r"C:\new"]), rf"C:\new;{saved}")
        self.assertEqual(setup.merged_path("", [r"C:\new"]), r"C:\new")

    def test_finds_a_python_that_is_not_mosaics(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            own, store, other = root / "home/tools/python", root / "WindowsApps", root / "other"
            for place in (own, store, other):
                place.mkdir(parents=True)
                (place / f"python{setup.EXE}").touch()
            with mock.patch.dict(setup.os.environ, {"MOSAIC_HOME": str(root / "home")}):
                path = setup.os.pathsep.join(map(str, (own, store, root / "none")))
                self.assertFalse(setup.has_other_python(path))
                self.assertTrue(setup.has_other_python(path + setup.os.pathsep + str(other)))

    def test_an_older_slangc_is_no_problem(self):
        self.assertIn("That is fine", setup.older_tool_note(setup.SLANGC, "old/slangc"))
        self.assertIn("too old", setup.older_tool_note(setup.COMPILER, "old/clang++"))

    @unittest.skipUnless(setup.WINDOWS, "shortcuts are for Windows")
    def test_makes_a_shortcut(self):
        with tempfile.TemporaryDirectory() as directory:
            link = Path(directory) / "it's a menu/Mosaic Editor.lnk"
            self.assertTrue(setup.create_shortcut(Path(sys.executable), link))
            self.assertTrue(link.is_file())

    def test_next_step_runs_the_game_when_there_is_one(self):
        with tempfile.TemporaryDirectory() as directory:
            templates = Path(directory)
            (templates / "mosaic-starter").mkdir()
            commands = setup.next_step(Path("/sdk/toolchain.cmake"), templates)
            self.assertEqual(commands[-1], f"./build/mosaic_starter{setup.EXE}")
            (templates / "mosaic-game").mkdir()
            commands = setup.next_step(Path("/sdk/toolchain.cmake"), templates)
            self.assertIn("mosaic-game", commands[0])
            self.assertEqual(commands[-1], f"./build/mosaic_game{setup.EXE}")

    def test_jobs_fit_in_memory(self):
        self.assertEqual(setup.job_count(6, 64), 6)
        self.assertEqual(setup.job_count(6, 4), 2)
        self.assertEqual(setup.job_count(6, 1), 1)
        self.assertEqual(setup.job_count(6, 0), 6)

    def test_toolchain_file_names_both_compilers(self):
        text = setup.toolchain_file(Path("/a b/clang++.exe"), Path("/sdk"), "Debug")
        self.assertIn('set(CMAKE_C_COMPILER "/a b/clang.exe")', text)
        self.assertIn('set(CMAKE_CXX_COMPILER "/a b/clang++.exe")', text)
        self.assertNotIn("SLANGC", text)
        text = setup.toolchain_file(
            Path("/usr/bin/g++-14"), Path("/sdk"), "Release", Path("/vk"), Path("/s/slangc")
        )
        self.assertIn('set(MOSAIC_SLANGC_EXECUTABLE "/s/slangc" CACHE FILEPATH "")', text)
        self.assertIn('set(CMAKE_C_COMPILER "/usr/bin/gcc-14")', text)
        self.assertIn('list(APPEND CMAKE_PREFIX_PATH "/vk")', text)

    def test_only_a_moved_build_is_removed(self):
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory)
            build = source / "build/preset"
            build.mkdir(parents=True)
            cache = build / "CMakeCache.txt"
            cache.write_text(f"CMAKE_HOME_DIRECTORY:INTERNAL={source.as_posix()}\n", encoding="utf-8")
            with contextlib.redirect_stdout(io.StringIO()):
                setup.remove_stale_build(source, "preset")
                self.assertTrue(build.is_dir())
                cache.write_text("CMAKE_HOME_DIRECTORY:INTERNAL=/elsewhere\n", encoding="utf-8")
                setup.remove_stale_build(source, "preset")
            self.assertFalse(build.exists())

    def test_presets_exist(self):
        self.assertIn(setup.SDK_PRESET, _common.PRESETS)


if __name__ == "__main__":
    unittest.main()
