#!/usr/bin/env python3
"""Enforce header hygiene and module layering boundaries across editor/src."""

from __future__ import annotations

from pathlib import Path
import re
import sys

sys.dont_write_bytecode = True

ROOT = Path(__file__).resolve().parents[1]
SRC = ROOT / "src"

FEATURE_MODULES = {
    "editor_ai_debug",
    "editor_anim_graph",
    "editor_assets",
    "editor_code",
    "editor_console",
    "editor_inspector",
    "editor_material",
    "editor_outliner",
    "editor_play",
    "editor_profiler",
    "editor_shell",
    "editor_rendering",
    "editor_statistics",
    "editor_theme_studio",
    "editor_viewport",
}

UI_HEADERS = {
    "host/ui_frame.hpp",
    "host/ui_registry.hpp",
    "host/editor_services.hpp",
}

FORBIDDEN_HEADERS = (
    re.compile(r"^windows\.h$", re.IGNORECASE),
    re.compile(r"^vulkan/"),
    re.compile(r"^SDL3/"),
    re.compile(r"^dxgi"),
    re.compile(r"^X11/"),
)

INCLUDE_RE = re.compile(r'^\s*#\s*include\s*([<"])([^>"]+)[>"]', re.MULTILINE)


def check_file(path: Path) -> list[str]:
    rel = path.relative_to(SRC)
    parts = rel.parts
    text = path.read_text(encoding="utf-8", errors="ignore")
    errors: list[str] = []

    is_main = rel.as_posix() == "main.cpp"
    in_host = len(parts) >= 2 and parts[0] == "host"
    own_feature = parts[1] if len(parts) >= 3 and parts[0] == "modules" and parts[1] in FEATURE_MODULES else None

    for match in INCLUDE_RE.finditer(text):
        inc = match.group(2).replace("\\", "/")
        for pat in FORBIDDEN_HEADERS:
            if pat.search(inc):
                errors.append(f"{rel.as_posix()}: forbidden OS/GPU header <{inc}>")
        if ".." in inc.split("/"):
            errors.append(f"{rel.as_posix()}: relative parent include '{inc}'")
        if inc.startswith("modules/"):
            inc_parts = inc.split("/")
            target_mod = inc_parts[1] if len(inc_parts) >= 2 else ""
            if own_feature and target_mod in FEATURE_MODULES and target_mod != own_feature:
                errors.append(
                    f"{rel.as_posix()}: sibling module include '{inc}' ({own_feature} -> {target_mod})"
                )
        if inc.startswith("host/") and not is_main and not in_host and inc not in UI_HEADERS:
            errors.append(f"{rel.as_posix()}: upward host include '{inc}'")
    return errors


def main() -> int:
    errors: list[str] = []
    files = sorted(p for p in SRC.rglob("*") if p.is_file() and p.suffix in (".hpp", ".cpp"))
    for path in files:
        errors.extend(check_file(path))
    if errors:
        for error in errors:
            print(f"[check_editor_layers][ERROR] {error}", file=sys.stderr)
        print(f"[check_editor_layers] FAILED with {len(errors)} violation(s)", file=sys.stderr)
        return 1
    print(f"[check_editor_layers] PASS ({len(files)} files checked)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
