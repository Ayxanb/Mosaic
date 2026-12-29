#!/usr/bin/env python3
"""Enforce Mosaic's acyclic module DAG, unified include/mosaic/ tree, and forbidden cross-module boundaries."""

from __future__ import annotations

import argparse
import json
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

MODULE_TABLE = ROOT / "engine" / "modules.json"
EXPORT_HEADER = ROOT / "engine" / "include" / "mosaic" / "base" / "export.hpp"
CATALOG = ROOT / "docs" / "reference" / "module-catalog.md"
ARCHITECTURE = ROOT / "docs" / "ARCHITECTURE.md"

MODULES: list[dict] = json.loads(MODULE_TABLE.read_text(encoding="utf-8"))


def allowed_edges(modules: list[dict]) -> dict[str, set[str]]:
    """Every module each module may use, directly or not. A module comes after what it requires."""
    allowed: dict[str, set[str]] = {}
    for module in modules:
        closure: set[str] = set()
        for required in module["requires"]:
            if required not in allowed:
                raise ValueError(
                    f"engine/modules.json: '{module['name']}' requires '{required}', "
                    "which is not listed above it"
                )
            closure |= {required} | allowed[required]
        allowed[module["name"]] = closure
    return allowed


ALLOWED = allowed_edges(MODULES)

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
    if dst in ALLOWED[src]:
        return None
    return "engine/modules.json does not let it"


def diagram_edges(architecture: str) -> set[tuple[str, str]]:
    """The edges of the module diagram, written as `a --> b & c`."""
    section = architecture.partition("### Acyclic Dependency DAG")[2]
    diagram = section.partition("```mermaid")[2].partition("```")[0]
    return {
        (src, dst.strip())
        for src, targets in re.findall(r"^\s*(\w+) --> (.+)$", diagram, re.MULTILINE)
        for dst in targets.split("&")
    }


def table_errors(
    modules: list[dict], export_header: str, catalog: str, architecture: str
) -> list[str]:
    """What is still missing for a module in the table."""
    errors = []
    graphics = {m["name"] for m in modules if m.get("graphics")}
    for module in modules:
        name = module["name"]
        if name not in ("math", "spatial") and (  # header-only, so nothing is exported
            f"#define MOSAIC_{name.upper()}_API " not in export_header
        ):
            errors.append(f"export.hpp: MOSAIC_{name.upper()}_API is missing")
        if f"| `mosaic::{name}` |" not in catalog:
            errors.append(f"module-catalog.md: no row for mosaic::{name}")
        # Everything else must stay usable in a build without graphics.
        if name not in graphics and (used := graphics & set(module["requires"])):
            errors.append(
                f"modules.json: {name} requires {sorted(used)}, but only graphics modules may"
            )
    table = {(m["name"], required) for m in modules for required in m["requires"]}
    drawn = diagram_edges(architecture)
    errors += [f"ARCHITECTURE.md: the diagram lacks {a} --> {b}" for a, b in sorted(table - drawn)]
    errors += [
        f"ARCHITECTURE.md: the diagram draws {a} --> {b}, which modules.json does not have"
        for a, b in sorted(drawn - table)
    ]
    return errors


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--strict", choices=["all"], default="all")
    parser.parse_args()
    root = ROOT
    include_dir = root / "engine" / "include"
    include_mosaic = include_dir / "mosaic"
    legacy_include_engine = include_dir / "engine"
    src_dir = root / "engine" / "src"

    errors = table_errors(
        MODULES, *(p.read_text(encoding="utf-8") for p in (EXPORT_HEADER, CATALOG, ARCHITECTURE))
    )
    known_directories = set(ALLOWED)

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
