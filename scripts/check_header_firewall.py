#!/usr/bin/env python3
"""Enforce Mosaic's Public Header Firewall on public SDK headers in engine/include/mosaic/ under -fno-exceptions -fno-rtti.

Every violation fails; there is no allow list.

Each header's result is cached under build/cache/header-firewall/ and reused only while the compiler,
its flags and search paths, this script, the set of files in the include roots, and the content of
every file the compile read are unchanged. Delete that directory to force a cold run.
"""

from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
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
CACHE_DIR = ROOT / "build" / "cache" / "header-firewall"
VENDOR_INCLUDE_DIRS = (ROOT / "engine/vendor/glm", ROOT / "engine/vendor/nlohmann/include")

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
        write_if_changed(
            out_dir / template.removesuffix(".in"),
            re.sub(r"@(\w+)@", lambda m: values[m.group(1)], text),
        )
    expected = {out_dir / template.removesuffix(".in") for template in HEADER_TEMPLATES}
    for path in out_dir.rglob("*"):
        if path.suffix in HEADER_SUFFIXES and path not in expected:
            path.unlink(missing_ok=True)


def write_if_changed(path: pathlib.Path, text: str) -> None:
    """Atomically replace path with text, leaving an already identical file untouched."""
    data = text.encode("utf-8")
    try:
        if path.read_bytes() == data:
            return
    except FileNotFoundError:
        pass
    path.parent.mkdir(parents=True, exist_ok=True)
    handle, temp = tempfile.mkstemp(dir=path.parent, suffix=".tmp")
    try:
        with os.fdopen(handle, "wb") as output:
            output.write(data)
        os.replace(temp, path)
    finally:
        pathlib.Path(temp).unlink(missing_ok=True)


def compile_command(compiler, generated_dir):
    return [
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
        *(arg for path in VENDOR_INCLUDE_DIRS for arg in ("-isystem", str(path))),
        "-fsyntax-only",
        "-H",
        "-x",
        "c++",
        "-",
    ]


def check(compiler, rel, generated_dir):
    """Compile one header alone; return its leaks, its errors, the files read and cacheability."""
    r = subprocess.run(
        compile_command(compiler, generated_dir),
        input=f"#include <{rel}>\n",
        text=True,
        capture_output=True,
        cwd=ROOT,
    )
    leaks = set()
    deps = set()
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
            deps.add(path)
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
    if not r.returncode:
        return leaks, [], deps, True
    errors = [f"{rel} failed syntax check", *(diagnostics[:6] or [r.stderr[-1500:]])]
    # A crash or kill can pass on retry, and a missing include names no file to watch.
    repeatable = (
        r.returncode == 1
        and bool(diagnostics)
        and not any("file not found" in line or "No such file" in line for line in diagnostics)
    )
    return leaks, errors, deps, repeatable


def digest(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


class FileHashes:
    """Content hashes of dependencies, each file read at most once per run."""

    def __init__(self):
        self._hashes: dict[str, str | None] = {}

    def get(self, path: str) -> str | None:
        key = os.path.normcase(os.path.abspath(os.path.join(ROOT, path)))
        if key not in self._hashes:
            try:
                self._hashes[key] = digest(pathlib.Path(key).read_bytes())
            except OSError:
                self._hashes[key] = None
        return self._hashes[key]


def fingerprint(compiler, generated_dir, hashes: FileHashes) -> str | None:
    """Hash everything that can change a result other than the content of the files read.

    Returns None when the compiler cannot describe itself, which disables the cache.
    """
    command = compile_command(compiler, generated_dir)
    # -v reports the version, target, config files and the resolved include search list.
    probe = subprocess.run(
        [arg for arg in command if arg not in {"-fsyntax-only", "-H"}][:-1] + ["-E", "-v", "-"],
        input="",
        text=True,
        capture_output=True,
        cwd=ROOT,
    )
    if probe.returncode:
        return None
    binary = os.stat(shutil.which(compiler) or compiler)
    # The names matter: a new file can shadow an include or flip __has_include.
    # Hashing here also records each file as it was before the compiles started.
    listing = []
    for root in (INCLUDE_DIR, generated_dir, *VENDOR_INCLUDE_DIRS):
        for path in sorted(root.rglob("*")):
            if path.is_file() and path.suffix != ".tmp":
                hashes.get(str(path))
                listing.append(path.as_posix())
    identity = [
        command,
        probe.stderr,
        binary.st_size,
        binary.st_mtime_ns,
        digest(pathlib.Path(__file__).read_bytes()),
        listing,
    ]
    return digest(json.dumps(identity).encode("utf-8"))


def cache_entry_path(rel: str) -> pathlib.Path:
    return CACHE_DIR / "results" / f"{digest(rel.encode('utf-8'))}.json"


def load_result(rel: str, key: str, hashes: FileHashes):
    """Return the cached (leaks, errors) for rel, or None when it has to be compiled."""
    try:
        entry = json.loads(cache_entry_path(rel).read_text(encoding="utf-8"))
        if entry["key"] != key:
            return None
        if any(hashes.get(path) != value for path, value in entry["deps"].items()):
            return None
        return set(entry["leaks"]), list(entry["errors"])
    except (OSError, ValueError, KeyError, TypeError, AttributeError):
        return None


def store_result(rel, key, hashes: FileHashes, leaks, errors, deps) -> None:
    recorded = {path: hashes.get(path) for path in sorted(deps)}
    if None in recorded.values():
        return
    entry = {"key": key, "deps": recorded, "leaks": sorted(leaks), "errors": errors}
    try:
        write_if_changed(cache_entry_path(rel), json.dumps(entry))
    except OSError:
        pass  # An unwritable entry only costs a recompile next time.


def check_headers(compiler, headers):
    """Check each header, reusing cached results; return (leaks, errors, cached count)."""
    generated_dir = CACHE_DIR / "generated"
    generated_dir.mkdir(parents=True, exist_ok=True)
    render_templates(generated_dir)
    hashes = FileHashes()
    key = fingerprint(compiler, generated_dir, hashes)

    def run(rel):
        if key and (cached := load_result(rel, key, hashes)):
            return *cached, True
        leaks, errors, deps, repeatable = check(compiler, rel, generated_dir)
        if key and repeatable:
            store_result(rel, key, hashes, leaks, errors, deps)
        return leaks, errors, False

    errors, leaks, reused = [], set(), 0
    with ThreadPoolExecutor(max_workers=os.cpu_count() or 1) as pool:
        for found, issues, cached in pool.map(run, headers):
            errors.extend(issues)
            leaks.update(found)
            reused += cached
    return leaks, errors, reused


def main() -> int:
    argparse.ArgumentParser(description=__doc__).parse_args()
    compiler = detect_cxx_compiler()
    if not compiler or not PUBLIC_SDK_HEADERS or LEGACY_ENGINE_INCLUDE.exists():
        print("Missing compiler, missing SDK, or legacy include tree", file=sys.stderr)
        return 1
    leaks, errors, reused = check_headers(compiler, PUBLIC_SDK_HEADERS)
    for leak in sorted(leaks):
        errors.append(f"Forbidden include {leak}")
    for error in errors:
        print(error, file=sys.stderr)
    print(
        f"Checked {len(PUBLIC_SDK_HEADERS)} headers individually with {compiler} "
        f"({reused} from cache), {len(errors)} errors"
    )
    return int(bool(errors))


if __name__ == "__main__":
    raise SystemExit(main())
