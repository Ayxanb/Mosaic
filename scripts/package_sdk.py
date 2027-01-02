#!/usr/bin/env python3
"""Package the SDK of a built preset and check the archive the way a user receives it.

The preset is installed into a staging directory, archived, extracted somewhere else, and the SDK
consumers are built and run against the extracted tree. Only an archive that passes is moved to
build/packages/sdk/, next to SHA256SUMS.txt. The preset must already be built.
"""

import argparse
import hashlib
import os
import platform
import re
import shutil
import stat
import subprocess
import sys
import tarfile
import tempfile
import zipfile
from pathlib import Path, PurePosixPath

sys.dont_write_bytecode = True

from _common import PRESETS, ROOT, BuildLockTimeoutError, acquire_build_lock
import verify_sdk

PACKAGES = ROOT / "build" / "packages" / "sdk"
CHECKSUMS = "SHA256SUMS.txt"
ARCHIVE_PREFIX = "mosaic-sdk-"
NOTICES = ("LICENSE", "THIRD_PARTY_LICENSES.md", "CHANGELOG.md")


class PackageError(Exception):
    pass


def engine_version(root: Path = ROOT) -> str:
    return (root / "VERSION").read_text(encoding="utf-8").strip()


def release_notes(changelog: str, version: str) -> str:
    """The body of the changelog section of one version."""
    heading = re.search(rf"^## \[{re.escape(version)}\].*$", changelog, re.MULTILINE)
    if not heading:
        raise PackageError(f"CHANGELOG.md has no '## [{version}]' section")
    rest = changelog[heading.end() :]
    following = re.search(r"^## \[", rest, re.MULTILINE)
    body = rest[: following.start() if following else len(rest)].strip()
    if not body:
        raise PackageError(f"the CHANGELOG.md section of {version} is empty")
    return body + "\n"


def check_release(tag: str, version: str, changelog: str) -> str:
    """Release notes for a tag, which must name the version in VERSION."""
    if tag != f"v{version}":
        raise PackageError(f"tag '{tag}' does not match VERSION, which needs 'v{version}'")
    return release_notes(changelog, version)


def cache_values(build: Path) -> dict[str, str]:
    cache = (build / "CMakeCache.txt").read_text(encoding="utf-8", errors="replace")
    return dict(re.findall(r"^([A-Za-z_]\w*)(?::\w+)?=(.*)$", cache, re.MULTILINE))


def toolchain_name(build: Path, preset: str) -> str:
    """Compiler and version of a configured build, for example gcc-14.2.0."""
    files = sorted(build.glob("CMakeFiles/*/CMakeCXXCompiler.cmake"), key=os.path.getmtime)
    if not files:
        raise PackageError(f"no compiler record under {build / 'CMakeFiles'}")
    text = files[-1].read_text(encoding="utf-8", errors="replace")
    values = dict(re.findall(r'^set\(CMAKE_CXX_COMPILER_(ID|VERSION) "([^"]*)"\)', text, re.MULTILINE))
    if not values.get("ID") or not values.get("VERSION"):
        raise PackageError(f"cannot read the compiler from {files[-1]}")
    name = {"GNU": "gcc"}.get(values["ID"], values["ID"].lower())
    if preset.startswith("win-mingw") and name == "clang":
        name = "llvm-mingw-clang"
    return f"{name}-{values['VERSION']}"


def package_name(version: str, system: str, machine: str, toolchain: str, preset: str) -> str:
    """Archive stem. The preset fixes the build type, link mode and features."""
    systems = {"win32": "windows", "linux": "linux"}
    if system not in systems:
        raise PackageError(f"SDK packaging supports Windows and Linux, not {system}")
    arch = {"amd64": "x86_64", "x86_64": "x86_64", "arm64": "aarch64", "aarch64": "aarch64"}
    cpu = arch.get(machine.lower(), machine.lower())
    return f"{ARCHIVE_PREFIX}{version}-{systems[system]}-{cpu}-{toolchain}-{preset}"


def machine_paths(build: Path) -> list[str]:
    """Directories of this machine that an installed SDK must not refer to."""
    cache = cache_values(build)
    candidates = [ROOT, Path.home()]
    candidates += [Path(value) for value in (os.environ.get("VULKAN_SDK"),) if value]
    if cache.get("Vulkan_INCLUDE_DIR", "").find("NOTFOUND") < 0 and cache.get("Vulkan_INCLUDE_DIR"):
        candidates.append(Path(cache["Vulkan_INCLUDE_DIR"]).parent)
    compiler = shutil.which(cache.get("CMAKE_CXX_COMPILER", ""))
    if compiler:
        candidates.append(Path(compiler).parent.parent)
    # System prefixes are the same on every machine of a platform.
    system = {"/", "/usr", "/usr/local"}
    return sorted({path.as_posix() for path in candidates if path.as_posix() not in system})


def absolute_path_references(prefix: Path, forbidden: list[str]) -> list[str]:
    """'file: path' for every installed CMake or pkg-config file that names a forbidden directory."""
    found = []
    for path in sorted(prefix.rglob("*")):
        if path.suffix not in (".cmake", ".pc") or not path.is_file():
            continue
        text = path.read_text(encoding="utf-8", errors="replace").replace("\\\\", "/").replace("\\", "/")
        for directory in forbidden:
            flags = re.IGNORECASE if re.match(r"[A-Za-z]:", directory) else 0
            if re.search(rf"{re.escape(directory)}(?![\w.-])", text, flags):
                found.append(f"{path.relative_to(prefix).as_posix()}: {directory}")
    return found


def stage_sdk(build: Path, stage: Path) -> None:
    verify_sdk.install_stage(build, stage)
    for name in NOTICES:
        source = ROOT / name
        if not source.is_file():
            raise PackageError(f"missing {name}")
        shutil.copy2(source, stage / name)
    if cache_values(build).get("MOSAIC_BUILD_TOOLS") == "ON":
        cook = stage / "bin" / ("mosaic-cook.exe" if sys.platform == "win32" else "mosaic-cook")
        if not cook.is_file():
            raise PackageError(f"the build has tools but the SDK lacks {cook.name}")


def safe_member(name: str) -> bool:
    """A relative archive path that stays below the directory it is extracted into."""
    parts = name.split("/")
    return bool(name) and not (
        name.startswith("/")
        or "\\" in name
        or "\0" in name
        or ":" in parts[0]
        or any(part in ("", ".", "..") for part in parts)
    )


def safe_link(member: str, target: str, top: str) -> bool:
    """Whether a symbolic link at member stays inside the top directory."""
    if not target or target.startswith("/") or "\\" in target or ":" in target:
        return False
    depth = list(PurePosixPath(member).parent.parts)
    for part in PurePosixPath(target).parts:
        if part == "..":
            if not depth:
                return False
            depth.pop()
        else:
            depth.append(part)
    return bool(depth) and depth[0] == top


def archive_members(stage: Path, top: str) -> list[tuple[Path, str]]:
    members = []
    for path in sorted(stage.rglob("*")):
        if path.is_dir() and not path.is_symlink():
            continue
        name = f"{top}/{path.relative_to(stage).as_posix()}"
        if not safe_member(name):
            raise PackageError(f"unsafe archive path: {name}")
        if path.is_symlink() and not safe_link(name, Path(os.readlink(path)).as_posix(), top):
            raise PackageError(f"symbolic link leaves the SDK: {name}")
        members.append((path, name))
    return members


def write_archive(stage: Path, archive: Path, top: str) -> None:
    members = archive_members(stage, top)
    if archive.name.endswith(".zip"):
        with zipfile.ZipFile(archive, "w", zipfile.ZIP_DEFLATED, compresslevel=6) as output:
            for path, name in members:
                if path.is_symlink():
                    raise PackageError(f"a zip archive cannot hold the symbolic link {name}")
                output.write(path, name)
    else:
        with tarfile.open(archive, "w:gz", compresslevel=6) as output:
            for path, name in members:
                output.add(path, name, recursive=False, filter=_anonymous)


def _anonymous(info: tarfile.TarInfo) -> tarfile.TarInfo:
    info.uid = info.gid = 0
    info.uname = info.gname = ""
    return info


def extract_tar(source: tarfile.TarFile, destination: Path) -> None:
    """Extract with the "data" filter, or with checks of our own before Python 3.11.4, which has none."""
    if hasattr(tarfile, "data_filter"):
        source.extractall(destination, filter="data")
        return
    for member in source.getmembers():
        name = member.name.removeprefix("./").rstrip("/")
        if name in ("", ".") and member.isdir():
            continue
        linked = member.issym() and safe_link(name, member.linkname, name.split("/")[0])
        if not safe_member(name) or not (member.isfile() or member.isdir() or linked):
            raise PackageError(f"unsafe archive member: {member.name!r}")
    source.extractall(destination)


def extract_archive(archive: Path, destination: Path, top: str) -> Path:
    """Extract after checking every member, and return the extracted top directory."""

    def check(name: str) -> None:
        if not safe_member(name) or name.split("/")[0] != top:
            raise PackageError(f"unsafe archive member: {name!r}")

    destination.mkdir(parents=True)
    if archive.name.endswith(".zip"):
        with zipfile.ZipFile(archive) as source:
            for info in source.infolist():
                check(info.filename)
                if stat.S_ISLNK(info.external_attr >> 16):
                    raise PackageError(f"symbolic link in a zip archive: {info.filename}")
            source.extractall(destination)
    else:
        with tarfile.open(archive, "r:gz") as source:
            for member in source.getmembers():
                check(member.name)
                if member.issym():
                    if not safe_link(member.name, member.linkname, top):
                        raise PackageError(f"symbolic link leaves the SDK: {member.name}")
                elif not member.isfile():
                    raise PackageError(f"unsupported archive member: {member.name}")
            extract_tar(source, destination)
    return destination / top


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as source:
        while block := source.read(1 << 20):
            digest.update(block)
    return digest.hexdigest()


def write_checksums(directory: Path) -> None:
    """List every SDK archive in the directory in the format sha256sum -c reads."""
    archives = sorted(
        path
        for path in directory.glob(f"{ARCHIVE_PREFIX}*")
        if path.name.endswith((".zip", ".tar.gz"))
    )
    output = directory / CHECKSUMS
    if not archives:
        output.unlink(missing_ok=True)
        return
    text = "".join(f"{sha256(path)}  {path.name}\n" for path in archives)
    output.write_text(text, encoding="utf-8", newline="\n")


def package(preset: str, directory: Path = PACKAGES) -> Path:
    build = ROOT / "build" / preset
    if not (build / "CMakeCache.txt").is_file():
        raise PackageError(f"build the preset first: {build}")
    stem = package_name(
        engine_version(), sys.platform, platform.machine(), toolchain_name(build, preset), preset
    )
    directory.mkdir(parents=True, exist_ok=True)
    final = directory / (stem + (".zip" if sys.platform == "win32" else ".tar.gz"))
    # An archive of an earlier run must not survive a failed one.
    final.unlink(missing_ok=True)
    write_checksums(directory)

    # Short directory names: Windows limits path lengths.
    with tempfile.TemporaryDirectory(dir=directory, prefix=".w-") as scratch:
        work = Path(scratch)
        stage, archive = work / "stage", work / final.name
        with acquire_build_lock(
            timeout=3600.0,
            metadata={"presets": [preset], "task": "package_sdk"},
            on_wait=lambda holder: print(f"waiting for the build lock ({holder})", flush=True),
        ):
            stage_sdk(build, stage)
            found = absolute_path_references(stage, machine_paths(build))
            if found:
                raise PackageError("absolute paths of this machine:\n  " + "\n  ".join(found))
            print(f"archiving {final.name}", flush=True)
            write_archive(stage, archive, stem)
            shutil.rmtree(stage)
            extracted = extract_archive(archive, work / "x", stem)
            moved = work / "x" / "moved SDK"
            extracted.rename(moved)
            verify_sdk.verify_prefix(moved, build, work)
        os.replace(archive, final)
    write_checksums(directory)
    return final


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument("--preset", choices=PRESETS, help="built preset to package")
    action.add_argument("--check-release", metavar="TAG", help="check a release tag and stop")
    parser.add_argument("--notes", type=Path, help="with --check-release, write the release notes")
    args = parser.parse_args()
    try:
        if args.check_release is not None:
            changelog = (ROOT / "CHANGELOG.md").read_text(encoding="utf-8")
            notes = check_release(args.check_release, engine_version(), changelog)
            if args.notes:
                args.notes.parent.mkdir(parents=True, exist_ok=True)
                args.notes.write_text(notes, encoding="utf-8", newline="\n")
            print(f"PASS: {args.check_release} matches VERSION and CHANGELOG.md")
        else:
            archive = package(args.preset)
            print(f"Package: {archive} ({archive.stat().st_size} bytes)")
    except (PackageError, ValueError, OSError, BuildLockTimeoutError, subprocess.SubprocessError) as error:
        print(f"FAIL: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
