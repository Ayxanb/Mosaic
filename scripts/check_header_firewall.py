#!/usr/bin/env python3
"""Enforce Mosaic's Public Header Firewall on public SDK headers in engine/include/mosaic/ under -fno-exceptions -fno-rtti.

Every violation fails; there is no allow list.
"""

from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
INCLUDE_DIR = ROOT / "engine" / "include"
LEGACY_ENGINE_INCLUDE = INCLUDE_DIR / "engine"
HEADER_SUFFIXES = {".h", ".hpp", ".hxx"}
VERSION_FILE = ROOT / "VERSION"

# Headers CMake generates: `<name>.in` is installed as `<name>` and checked like the others.
HEADER_TEMPLATES = tuple(
    sorted(
        p.relative_to(INCLUDE_DIR).as_posix()
        for p in (INCLUDE_DIR / "mosaic").rglob("*.in")
        if p.with_suffix("").suffix in HEADER_SUFFIXES
    )
)

PUBLIC_SDK_HEADERS = tuple(
    sorted(
        [
            p.relative_to(INCLUDE_DIR).as_posix()
            for p in (INCLUDE_DIR / "mosaic").rglob("*")
            if p.suffix in HEADER_SUFFIXES
        ]
        + [name.removesuffix(".in") for name in HEADER_TEMPLATES]
    )
)

FORBIDDEN_HEADERS = (
    "/vulkan/",
    "/SDL3/",
    "/miniaudio.h",
    "/meshoptimizer.h",
    "/assimp/",
    "/tracy/",
    "/volk.h",
    "/vk_mem_alloc.h",
    "/Recast",
    "/Detour",
    "/nlohmann/json.hpp",
    "Jolt/",
    "slang.h",
    "windows.h",
    "/iostream",
    "/regex",
    "/filesystem",
    "/typeindex",
)


def detect_cxx_compiler() -> str | None:
    """Resolve a C++23-capable compiler from CXX, clang++, or g++."""
    env_cxx = os.environ.get("CXX", "").strip()
    if env_cxx:
        resolved = shutil.which(env_cxx)
        if resolved:
            return resolved
        if pathlib.Path(env_cxx).is_file():
            return env_cxx
    for candidate in ("clang++", "g++"):
        resolved = shutil.which(candidate)
        if resolved:
            return resolved
    return None


def render_templates(out_dir: pathlib.Path) -> None:
    """Write every header template into out_dir with the values CMake would substitute."""
    version = VERSION_FILE.read_text(encoding="utf-8").strip()
    parts = version.split(".")
    if len(parts) != 3 or not all(part.isdigit() for part in parts):
        raise ValueError(f"VERSION must hold MAJOR.MINOR.PATCH, not {version!r}")
    values = {
        "PROJECT_VERSION": version,
        "PROJECT_VERSION_MAJOR": parts[0],
        "PROJECT_VERSION_MINOR": parts[1],
        "PROJECT_VERSION_PATCH": parts[2],
    }
    for template in HEADER_TEMPLATES:
        text = (INCLUDE_DIR / template).read_text(encoding="utf-8")
        unknown = sorted(set(re.findall(r"@(\w+)@", text)) - values.keys())
        if unknown:
            raise ValueError(f"{template}: no value for {', '.join(unknown)}")
        target = out_dir / template.removesuffix(".in")
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(
            re.sub(r"@(\w+)@", lambda m: values[m.group(1)], text), encoding="utf-8", newline="\n"
        )


def check(compiler, rel, generated_dir):
    cmd = [
        compiler,
        f"-std={os.environ.get('MOSAIC_FIREWALL_CXX_STD', 'c++23')}",
        *os.environ.get("MOSAIC_FIREWALL_CXXFLAGS", "").split(),
        "-fno-exceptions",
        "-fno-rtti",
        "-DGLM_ENABLE_EXPERIMENTAL",
        "-DGLM_FORCE_DEPTH_ZERO_TO_ONE",
        "-DJSON_NOEXCEPTION",
        "-DJSON_HAS_FILESYSTEM=0",
        "-Wall",
        "-Wextra",
        "-Werror",
        "-I",
        str(INCLUDE_DIR),
        "-I",
        str(generated_dir),
        "-isystem",
        str(ROOT / "engine/vendor/glm"),
        "-isystem",
        str(ROOT / "engine/vendor/nlohmann/include"),
        "-fsyntax-only",
        "-H",
        "-x",
        "c++",
        "-",
    ]
    r = subprocess.run(cmd, input=f"#include <{rel}>\n", text=True, capture_output=True)
    leaks = set()
    diagnostics = []
    project_dirs = tuple(
        str(path).replace("\\", "/").lower() for path in (INCLUDE_DIR, generated_dir)
    )
    stack: list[tuple[int, str]] = []
    for line in r.stderr.splitlines():
        if line.startswith("."):
            dots, _, raw_path = line.partition(" ")
            depth = len(dots)
            path = raw_path.strip().replace("\\", "/")
            while stack and stack[-1][0] >= depth:
                stack.pop()
            parent_is_project = not stack or stack[-1][1].lower().startswith(
                project_dirs
            )
            for bad in FORBIDDEN_HEADERS:
                if bad == "windows.h" and not parent_is_project:
                    continue
                if bad.endswith("/") or bad in {"/Recast", "/Detour"}:
                    matches = bad in path
                else:
                    matches = path.endswith(bad)
                if matches:
                    leaks.add(f"{rel} {bad}")
            stack.append((depth, path))
        elif "error:" in line:
            diagnostics.append(line)
    if r.returncode:
        return leaks, [
            f"{rel} failed syntax check",
            *(diagnostics[:6] or [r.stderr[-1500:]]),
        ]
    return leaks, []


def main() -> int:
    argparse.ArgumentParser(description=__doc__).parse_args()
    compiler = detect_cxx_compiler()
    if not compiler or not PUBLIC_SDK_HEADERS or LEGACY_ENGINE_INCLUDE.exists():
        print("Missing compiler, missing SDK, or legacy include tree", file=sys.stderr)
        return 1
    errors, leaks = [], set()
    with tempfile.TemporaryDirectory(prefix="mosaic-firewall-") as scratch:
        generated_dir = pathlib.Path(scratch)
        render_templates(generated_dir)
        with ThreadPoolExecutor(max_workers=os.cpu_count() or 1) as pool:
            for found, issues in pool.map(
                lambda p: check(compiler, p, generated_dir), PUBLIC_SDK_HEADERS
            ):
                errors.extend(issues)
                leaks.update(found)
    for leak in sorted(leaks):
        errors.append(f"Forbidden include {leak}")
    for error in errors:
        print(error, file=sys.stderr)
    print(
        f"Checked {len(PUBLIC_SDK_HEADERS)} headers individually with {compiler}, "
        f"{len(errors)} errors"
    )
    return int(bool(errors))


if __name__ == "__main__":
    raise SystemExit(main())
