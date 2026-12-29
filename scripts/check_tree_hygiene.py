#!/usr/bin/env python3
"""Verify maintained source/doc trees and repo root are free of empty directories, stray artifacts, orphaned shaders, unregistered C++ sources, and SLOC ceiling violations."""

from __future__ import annotations

import fnmatch
import os
import re
import sys
from pathlib import Path

sys.dont_write_bytecode = True

from _common import ROOT, blank_cpp_comments

MAINTAINED_TREES = (
    "cmake",
    "docs",
    "engine/assets",
    "engine/include",
    "engine/src",
    "examples",
    "scripts",
    "templates",
    "tests",
    "tools",
)

IGNORED_DIRS = {"__pycache__"}

FORBIDDEN_EXTENSIONS = {
    ".spv",
    ".o",
    ".obj",
    ".pdb",
    ".ilk",
    ".exp",
    ".log",
    ".tmp",
    ".bak",
    ".orig",
    ".swp",
    ".dmp",
    ".tracy",
}

FORBIDDEN_NAMES = {
    "Thumbs.db",
    ".DS_Store",
    "CMakeCache.txt",
    ".ninja_log",
    ".ninja_deps",
}

ROOT_ALLOWED_JSON = {
    "CMakePresets.json",
}

ROOT_ALLOWED_TXT = {
    "CMakeLists.txt",
}

ROOT_ALLOWED_DIRS = {
    "build",
    "cmake",
    "docs",
    "editor",
    "engine",
    "examples",
    "scripts",
    "sdk",  # installed by scripts/setup.py; ignored by git
    "templates",
    "tests",
    "tools",
}

SHADER_DIR = "engine/assets/shaders_slang"
SHADER_REGISTRY = "cmake/SlangShaders.cmake"
SHADER_INCLUDE_RE = re.compile(r'^\s*(?:#include\s+"|import\s+)(\w+)', re.MULTILINE)

# First-party engine budget in source lines: blank lines and comments are free.
SLOC_CEILING = 90_000
SLOC_EXTENSIONS = {".hpp", ".h", ".cpp", ".inl"}

# Vendor single-TU wrapper units owned by cmake/deps/*.cmake rather than per-module CMakeLists.txt.
VENDOR_IMPL_UNITS = {
    "audio/miniaudio_impl.cpp",
    "audio/stb_vorbis_impl.cpp",
    "physics/jolt_impl.cpp",
}


def listed_paths(cmake_file: Path) -> set[str]:
    """Return every path-like word of a CMake file, without comments and variable prefixes."""
    text = re.sub(r"#.*", "", cmake_file.read_text(encoding="utf-8", errors="replace"))
    text = re.sub(r"\$\{\w+\}/", "", text)
    text = re.sub(r"\$\{\w+\}", "*", text)
    return set(re.findall(r"[\w./+*-]+", text))


def is_listed(path: str, listed: set[str]) -> bool:
    """Whether a file is listed, also as one choice of a name like sdl3/surface_${BACKEND}.cpp."""
    return path in listed or any(
        fnmatch.fnmatchcase(path, word) for word in listed if re.search(r"\w\*\.cpp$", word)
    )


def check_root(root: Path) -> list[str]:
    """Inspect repository root for stray runtime/trace/build artifacts."""
    errors: list[str] = []
    if not root.is_dir():
        return errors

    for entry in sorted(root.iterdir(), key=lambda p: p.name):
        name = entry.name
        if entry.is_dir():
            if name == "out":
                # worktree.py keeps checkouts here; build/ is routinely deleted.
                if [child.name for child in entry.iterdir()] != ["worktrees"]:
                    errors.append("out/: may only contain worktrees/")
            elif name not in ROOT_ALLOWED_DIRS and not name.startswith("."):
                errors.append(f"{name}/: unexpected directory in repository root")
        elif entry.is_file():
            suffix = entry.suffix.lower()
            if name in FORBIDDEN_NAMES or suffix in FORBIDDEN_EXTENSIONS:
                errors.append(
                    f"{name}: forbidden generated/stray artifact in repository root"
                )
            elif suffix == ".json" and name not in ROOT_ALLOWED_JSON:
                errors.append(f"{name}: stray JSON/trace artifact in repository root")
            elif suffix == ".txt" and name not in ROOT_ALLOWED_TXT:
                errors.append(f"{name}: stray TXT artifact in repository root")

    return errors


def count_first_party_sloc(root: Path) -> tuple[int, int]:
    """Count source lines (no blanks or comments) and files in engine/, excluding engine/vendor/."""
    total = 0
    files = 0
    for tree in ("engine/include", "engine/src"):
        for path in (root / tree).rglob("*"):
            if not path.is_file() or path.suffix.lower() not in SLOC_EXTENSIONS:
                continue
            files += 1
            code = blank_cpp_comments(path.read_text(encoding="utf-8", errors="ignore"))
            total += sum(1 for line in code.splitlines() if line.strip())
    return total, files


def check_shaders(root: Path) -> list[str]:
    """Report Slang files that are neither compiled by CMake nor included by another shader."""
    shaders = sorted((root / SHADER_DIR).glob("*.slang"))
    if not shaders:
        return []
    registry = root / SHADER_REGISTRY
    cmake = registry.read_text(encoding="utf-8") if registry.is_file() else ""
    used = set(re.findall(r"\w+", re.sub(r"#.*", "", cmake)))
    for shader in shaders:
        includes = SHADER_INCLUDE_RE.findall(shader.read_text(encoding="utf-8"))
        used.update(name for name in includes if name != shader.stem)
    return [
        f"{SHADER_DIR}/{shader.name}: not registered in {SHADER_REGISTRY} or included by a shader"
        for shader in shaders
        if shader.stem not in used
    ]


def check_trees(root: Path, *, sloc_ceiling: int = SLOC_CEILING) -> list[str]:
    errors: list[str] = []

    errors.extend(check_root(root))

    for rel_tree in MAINTAINED_TREES:
        base = root / rel_tree
        if not base.is_dir():
            continue
        for current, subdirs, files in os.walk(base):
            subdirs[:] = sorted(d for d in subdirs if d not in IGNORED_DIRS)
            files = sorted(files)
            cur_path = Path(current)
            rel_dir = cur_path.relative_to(root).as_posix()

            if not subdirs and not files:
                errors.append(f"{rel_dir}: empty directory")
                continue

            if ".gitkeep" in files and (len(files) > 1 or len(subdirs) > 0):
                errors.append(
                    f"{rel_dir}/.gitkeep: redundant placeholder in non-empty directory"
                )

            for name in files:
                file_path = cur_path / name
                rel_file = file_path.relative_to(root).as_posix()
                if (
                    name in FORBIDDEN_NAMES
                    or file_path.suffix.lower() in FORBIDDEN_EXTENSIONS
                ):
                    errors.append(
                        f"{rel_file}: forbidden generated/stray artifact in source tree"
                    )

    # Verify every engine/src/<module>/**/*.cpp is listed in its owning module's CMakeLists.txt
    # or a *.cmake file beside it.
    engine_src = root / "engine/src"
    if engine_src.is_dir():
        for mod_dir in sorted(p for p in engine_src.iterdir() if p.is_dir()):
            cpp_files = sorted(mod_dir.rglob("*.cpp"))
            if not cpp_files:
                continue
            cmake_file = mod_dir / "CMakeLists.txt"
            if not cmake_file.is_file():
                errors.append(
                    f"engine/src/{mod_dir.name}: missing per-module CMakeLists.txt"
                )
                continue
            listed = listed_paths(cmake_file).union(
                *(listed_paths(part) for part in mod_dir.rglob("*.cmake"))
            )
            for cpp in cpp_files:
                rel_from_src = cpp.relative_to(engine_src).as_posix()
                if rel_from_src in VENDOR_IMPL_UNITS:
                    continue
                rel_from_mod = cpp.relative_to(mod_dir).as_posix()
                if not is_listed(rel_from_mod, listed):
                    errors.append(
                        f"engine/src/{rel_from_src}: unregistered source missing from engine/src/{mod_dir.name}/CMakeLists.txt"
                    )

    # Verify every tests/**/test_*.cpp (excluding standalone subprojects) is listed in
    # tests/CMakeLists.txt.
    tests_dir = root / "tests"
    tests_cmake = tests_dir / "CMakeLists.txt"
    if tests_dir.is_dir() and tests_cmake.is_file():
        listed = listed_paths(tests_cmake)
        excluded_test_dirs = {"hot_reload", "sdk_consumers"}
        for test_cpp in sorted(tests_dir.rglob("test_*.cpp")):
            rel_parts = test_cpp.relative_to(tests_dir).parts
            if rel_parts and rel_parts[0] in excluded_test_dirs:
                continue
            rel_from_tests = test_cpp.relative_to(tests_dir).as_posix()
            if rel_from_tests not in listed:
                errors.append(
                    f"tests/{rel_from_tests}: unregistered test missing from tests/CMakeLists.txt"
                )

    # Verify every examples/<sample>/src/*.cpp is listed in examples/<sample>/CMakeLists.txt.
    examples_dir = root / "examples"
    if examples_dir.is_dir():
        for sample_dir in sorted(p for p in examples_dir.iterdir() if p.is_dir()):
            sample_cmake = sample_dir / "CMakeLists.txt"
            sample_src = sample_dir / "src"
            if not sample_cmake.is_file() or not sample_src.is_dir():
                continue
            listed = listed_paths(sample_cmake)
            for cpp in sorted(sample_src.rglob("*.cpp")):
                rel_from_sample = cpp.relative_to(sample_dir).as_posix()
                rel_from_src = cpp.relative_to(sample_src).as_posix()
                if rel_from_sample not in listed and rel_from_src not in listed:
                    errors.append(
                        f"examples/{sample_dir.name}/{rel_from_sample}: unregistered source missing from examples/{sample_dir.name}/CMakeLists.txt"
                    )

    errors.extend(check_shaders(root))

    sloc, sloc_files = count_first_party_sloc(root)
    if sloc > sloc_ceiling:
        errors.append(
            f"engine/: SLOC ceiling exceeded ({sloc:,} > {sloc_ceiling:,} across {sloc_files} first-party files)"
        )

    return errors


def main() -> int:
    errors = check_trees(ROOT)
    for error in errors:
        print(f"[hygiene][ERROR] {error}", file=sys.stderr)
    if not errors:
        sloc, sloc_files = count_first_party_sloc(ROOT)
        print(
            "[hygiene] Source tree clean: no empty directories, stray root/tree artifacts, "
            "redundant .gitkeep, orphaned shaders, or unregistered sources "
            f"({sloc:,} / {SLOC_CEILING:,} SLOC across {sloc_files} first-party files)."
        )
    return int(bool(errors))


if __name__ == "__main__":
    raise SystemExit(main())
