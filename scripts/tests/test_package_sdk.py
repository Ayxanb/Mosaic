"""Tests for SDK packaging."""

from __future__ import annotations

import io
import sys
import tarfile
import tempfile
import unittest
import zipfile
from pathlib import Path
from unittest import mock

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import package_sdk  # noqa: E402

CHANGELOG = """# Changelog

## [Unreleased]

## [1.2.0] - 2026-01-02

### Added

- A thing.

## [1.1.0] - 2025-01-01

- Older.
"""


class ReleaseTests(unittest.TestCase):
    def test_notes_are_the_section_of_the_version(self):
        notes = package_sdk.check_release("v1.2.0", "1.2.0", CHANGELOG)
        self.assertEqual(notes, "### Added\n\n- A thing.\n")

    def test_wrong_tag_missing_section_and_empty_section_fail(self):
        for tag, version in (("v1.2.1", "1.2.0"), ("1.2.0", "1.2.0"), ("v1.3.0", "1.3.0")):
            with self.assertRaises(package_sdk.PackageError):
                package_sdk.check_release(tag, version, CHANGELOG)
        with self.assertRaises(package_sdk.PackageError):
            package_sdk.release_notes("## [1.0.0]\n\n## [0.9.0]\n- x\n", "1.0.0")


class NameTests(unittest.TestCase):
    def test_name_has_version_platform_toolchain_and_preset(self):
        self.assertEqual(
            package_sdk.package_name("0.2.0", "win32", "AMD64", "llvm-mingw-clang-20.1.0", "p"),
            "mosaic-sdk-0.2.0-windows-x86_64-llvm-mingw-clang-20.1.0-p",
        )
        with self.assertRaises(package_sdk.PackageError):
            package_sdk.package_name("0.2.0", "darwin", "arm64", "clang-1", "p")

    def test_toolchain_comes_from_the_build(self):
        with tempfile.TemporaryDirectory() as tmp:
            record = Path(tmp) / "CMakeFiles" / "4.0" / "CMakeCXXCompiler.cmake"
            record.parent.mkdir(parents=True)
            record.write_text(
                'set(CMAKE_CXX_COMPILER_ID "Clang")\nset(CMAKE_CXX_COMPILER_VERSION "20.1.0")\n',
                encoding="utf-8",
            )
            name = package_sdk.toolchain_name(Path(tmp), "win-mingw-shipping")
        self.assertEqual(name, "llvm-mingw-clang-20.1.0")


class ArchiveTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.dir = Path(temp.name)

    def test_member_and_link_safety(self):
        self.assertTrue(package_sdk.safe_member("top/lib/a.a"))
        for name in ("", "/a", "top/../a", "C:/a", "top\\a", "top//a", "./a"):
            self.assertFalse(package_sdk.safe_member(name), name)
        self.assertTrue(package_sdk.safe_link("top/lib/a.so", "a.so.1", "top"))
        self.assertTrue(package_sdk.safe_link("top/lib/a.so", "../bin/a", "top"))
        for target in ("/etc/passwd", "../../other/a", "../.."):
            self.assertFalse(package_sdk.safe_link("top/lib/a.so", target, "top"), target)

    def test_round_trip(self):
        stage = self.dir / "stage"
        (stage / "lib").mkdir(parents=True)
        (stage / "lib" / "a.txt").write_bytes(b"data")
        for suffix in (".zip", ".tar.gz"):
            archive = self.dir / f"sdk{suffix}"
            package_sdk.write_archive(stage, archive, "top")
            top = package_sdk.extract_archive(archive, self.dir / f"x{suffix}", "top")
            self.assertEqual((top / "lib" / "a.txt").read_bytes(), b"data")

    def test_escaping_members_are_not_extracted(self):
        bad_zip = self.dir / "bad.zip"
        with zipfile.ZipFile(bad_zip, "w") as output:
            output.writestr("top/../../evil", "x")
        bad_tar = self.dir / "bad.tar.gz"
        with tarfile.open(bad_tar, "w:gz") as output:
            info = tarfile.TarInfo("other/evil")
            info.size = 1
            output.addfile(info, io.BytesIO(b"x"))
        for archive in (bad_zip, bad_tar):
            with self.assertRaises(package_sdk.PackageError):
                package_sdk.extract_archive(archive, self.dir / f"out-{archive.name}", "top")

    def test_checksums_cover_the_archives_present(self):
        archive = self.dir / "mosaic-sdk-1.zip"
        archive.write_bytes(b"abc")
        (self.dir / "other.txt").write_bytes(b"x")
        package_sdk.write_checksums(self.dir)
        self.assertEqual(
            (self.dir / "SHA256SUMS.txt").read_bytes(),
            b"ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad  mosaic-sdk-1.zip\n",
        )
        archive.unlink()
        package_sdk.write_checksums(self.dir)
        self.assertFalse((self.dir / "SHA256SUMS.txt").exists())

    def test_machine_paths_in_cmake_files_are_found(self):
        (self.dir / "a.cmake").write_text('set(x "D:\\\\src\\\\repo/lib")', encoding="utf-8")
        (self.dir / "b.cmake").write_text('set(x "D:/src/repository")', encoding="utf-8")
        self.assertEqual(
            package_sdk.absolute_path_references(self.dir, ["D:/src/repo"]),
            ["a.cmake: D:/src/repo"],
        )

    def test_a_failed_verification_leaves_no_archive(self):
        root = self.dir / "root"
        build = root / "build" / "win-mingw-debug"
        build.mkdir(parents=True)
        (build / "CMakeCache.txt").write_text("", encoding="utf-8")
        (root / "VERSION").write_text("1.0.0\n", encoding="utf-8")
        output = self.dir / "packages"
        output.mkdir()

        def stage_sdk(_build, stage):
            stage.mkdir()
            (stage / "f").write_bytes(b"x")

        lock = mock.MagicMock()
        with (
            mock.patch.object(package_sdk, "ROOT", root),
            mock.patch.object(package_sdk, "engine_version", return_value="1.0.0"),
            mock.patch.object(package_sdk, "toolchain_name", return_value="gcc-1"),
            mock.patch.object(package_sdk, "stage_sdk", stage_sdk),
            mock.patch.object(package_sdk, "machine_paths", return_value=[]),
            mock.patch.object(package_sdk, "acquire_build_lock", lock),
            mock.patch.object(package_sdk.sys, "platform", "linux"),
            mock.patch.object(package_sdk.verify_sdk, "verify_prefix", side_effect=OSError("no")),
            mock.patch("builtins.print"),
        ):
            with self.assertRaises(OSError):
                package_sdk.package("win-mingw-debug", output)
        self.assertEqual(list(output.iterdir()), [])


if __name__ == "__main__":
    unittest.main()
