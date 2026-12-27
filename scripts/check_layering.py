#!/usr/bin/env python3
"""Enforce Mosaic's acyclic module DAG, unified include/mosaic/ tree, and forbidden cross-module boundaries."""

from __future__ import annotations

import argparse
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent

INCLUDE_MOSAIC_RE = re.compile(r'#\s*include\s*[<"]mosaic/([^/]+)/([^">]+)[">]')
LEGACY_INCLUDE_RE = re.compile(r'#\s*include\s*[<"]engine/([^">]+)[">]')
INTERNAL_INCLUDE_RE = re.compile(r'#\s*include\s*[<"]mosaic_internal/([^">]+)[">]')

# Build-only private headers (engine/src/internal/mosaic_internal/), shared by
# engine sources and tools through the non-installed mosaic_json_internal target.
# Not a module: never reachable from public headers.
INTERNAL_HEADER_ROOT = "internal"

# Module ranks. A module may include any lower rank; edges within one rank must be listed below.
RANKS = {
    "base": 0,
    "math": 0,
    "platform": 0,
    "spatial": 0,
    "core": 1,
    "rhi": 1,
    "stats": 1,
    "app": 2,
    "assets": 2,
    "modules": 2,
    "ecs": 3,
    "gfx": 3,
    "input": 3,
    "scene": 3,
    "serialize": 3,
    "ai": 4,
    "animation": 4,
    "audio": 4,
    "gfx_2d": 4,
    "gfx_3d": 4,
    "physics": 4,
    "ui": 4,
    "anim_gfx": 5,
}

SAME_RANK_EDGES = {
    ("math", "base"),
    ("platform", "base"),
    ("spatial", "base"),
    ("spatial", "math"),
    ("modules", "app"),
    ("assets", "modules"),
    ("serialize", "ecs"),
    ("scene", "ecs"),
    ("scene", "serialize"),
    ("gfx_2d", "ui"),
}

# Everything else must stay usable in a build without graphics.
GRAPHICS_MODULES = {"rhi", "gfx", "gfx_2d", "gfx_3d", "anim_gfx"}

FORBIDDEN_HEADERS = {
    "asset_archive.hpp",
    "asset_database.hpp",
    "large_world.hpp",
    "game_module.hpp",
    "renderer.hpp",
    "shader_library.hpp",
    "shader_program.hpp",
    "gdeflate_decoder.hpp",
    "job_pool.hpp",
}


def edge_error(src: str, dst: str) -> str | None:
    """Explain why module src may not include module dst, or return None if it may."""
    if dst in GRAPHICS_MODULES and src not in GRAPHICS_MODULES:
        return "only graphics modules may use graphics"
    if RANKS[dst] > RANKS[src]:
        return f"upward include, rank {RANKS[src]} -> {RANKS[dst]}"
    if RANKS[dst] == RANKS[src] and (src, dst) not in SAME_RANK_EDGES:
        return f"undeclared edge within rank {RANKS[src]}"
    return None


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--strict", choices=["all"], default="all")
    parser.parse_args()
    root = ROOT
    include_dir = root / "engine" / "include"
    include_mosaic = include_dir / "mosaic"
    legacy_include_engine = include_dir / "engine"
    src_dir = root / "engine" / "src"

    errors: list[str] = []
    known_directories = set(RANKS)

    if legacy_include_engine.exists() and any(legacy_include_engine.rglob("*")):
        errors.append(
            "Legacy engine/include/engine/ directory still exists; all headers must live under engine/include/mosaic/."
        )

    # Enforce that every module directory under engine/include/mosaic/ and engine/src/ is registered
    for mod_root in (include_mosaic, src_dir):
        if not mod_root.is_dir():
            continue
        for sub in sorted(mod_root.iterdir()):
            if mod_root == src_dir and sub.name == INTERNAL_HEADER_ROOT:
                continue
            if sub.is_dir() and sub.name not in known_directories:
                errors.append(
                    f"{sub.relative_to(root)}: unregistered module directory '{sub.name}'"
                )

    # Enforce zero legacy #include <engine/...> across the entire engine/ tree
    for scan_dir in (include_mosaic, src_dir):
        if not scan_dir.exists():
            continue
        for p in sorted(scan_dir.rglob("*")):
            if p.suffix not in (".hpp", ".h", ".cpp", ".inl"):
                continue
            text = p.read_text(encoding="utf-8", errors="ignore")
            for m in LEGACY_INCLUDE_RE.finditer(text):
                errors.append(
                    f"{p.relative_to(root)}: legacy #include <engine/{m.group(1)}> (must use <mosaic/...>)"
                )
            if scan_dir == include_mosaic:
                for m in INTERNAL_INCLUDE_RE.finditer(text):
                    errors.append(
                        f"{p.relative_to(root)}: public header includes build-only <mosaic_internal/{m.group(1)}>"
                    )

    # Check every include between modules
    mosaic_files = sorted(
        p
        for directory in (include_mosaic, src_dir)
        for p in directory.rglob("*")
        if p.suffix in (".h", ".hpp", ".cpp", ".inl", ".c", ".cc", ".cxx", ".hxx")
    )

    for p in mosaic_files:
        tree = include_mosaic if p.is_relative_to(include_mosaic) else src_dir
        directory = p.relative_to(tree).parts[0]
        if directory not in known_directories:
            continue
        src_mod = directory
        text = p.read_text(encoding="utf-8", errors="ignore")
        for dst_dir, header in INCLUDE_MOSAIC_RE.findall(text):
            rel = p.relative_to(root)
            if dst_dir not in known_directories:
                errors.append(f"{rel}: unknown module {dst_dir}")
                continue
            if header in FORBIDDEN_HEADERS:
                errors.append(f"{rel}: includes deleted legacy header {dst_dir}/{header}")
            dst_mod = dst_dir
            if dst_mod != src_mod and (reason := edge_error(src_mod, dst_mod)):
                errors.append(
                    f"{rel}: forbidden dependency {src_mod} -> {dst_mod} ({reason})"
                )

    if errors:
        for e in errors:
            print(f"ERROR: {e}", file=sys.stderr)
        return 1
    print(
        f"check_layering.py PASSED ({len(mosaic_files)} Mosaic module files checked, 0 legacy includes, 0 forbidden edges)."
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
