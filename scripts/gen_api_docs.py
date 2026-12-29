#!/usr/bin/env python3
"""Generate the API reference of the public headers into build/docs/api with Doxygen."""

from __future__ import annotations

import json
import re
import shutil
import subprocess
import sys
from pathlib import Path

sys.dont_write_bytecode = True

ROOT = Path(__file__).resolve().parent.parent
DOXYFILE = ROOT / "docs" / "Doxyfile"
OUTPUT_DIR = ROOT / "build" / "docs" / "api"
VERSION_RE = re.compile(r"^\d+\.\d+\.\d+$")


def read_version(root: Path = ROOT) -> str:
    path = root / "VERSION"
    if not path.is_file():
        raise ValueError(f"{path} is missing")
    version = path.read_text(encoding="utf-8").strip()
    if not VERSION_RE.match(version):
        raise ValueError(f"{path} does not hold MAJOR.MINOR.PATCH: {version!r}")
    return version


def find_version_header(version: str, root: Path = ROOT) -> Path | None:
    """The newest mosaic/base/version.hpp that a configured build generated for this version."""
    pattern = re.compile(rf'MOSAIC_VERSION_STRING\s+"{re.escape(version)}')
    matches = [
        path
        for path in (root / "build").glob("*/**/mosaic/base/version.hpp")
        if pattern.search(path.read_text(encoding="utf-8", errors="replace"))
    ]
    return max(matches, key=lambda p: p.stat().st_mtime, default=None)


def quoted(path: Path) -> str:
    return f'"{path.as_posix()}"'


def export_macros(root: Path = ROOT) -> list[str]:
    """One Doxygen setting per module that removes its export macro from the signatures."""
    modules = json.loads((root / "engine" / "modules.json").read_text(encoding="utf-8"))
    return [f"PREDEFINED += MOSAIC_{m['name'].upper()}_API=" for m in modules]


def build_config(version: str, header: Path | None) -> str:
    lines = [
        DOXYFILE.read_text(encoding="utf-8"),
        f"PROJECT_NUMBER = {version}",
        f"OUTPUT_DIRECTORY = {quoted(OUTPUT_DIR)}",
        *export_macros(),
    ]
    if header is not None:
        # The generated header lives in a build tree; strip that prefix so it reads as mosaic/base/.
        include_dir = header.parents[2]
        lines += [
            f"INPUT += {quoted(header)}",
            f"STRIP_FROM_PATH += {quoted(include_dir)}",
            f"STRIP_FROM_INC_PATH += {quoted(include_dir)}",
        ]
    return "\n".join(lines) + "\n"


def main() -> int:
    doxygen = shutil.which("doxygen")
    if doxygen is None:
        print(
            "gen_api_docs.py: doxygen was not found on PATH. Install Doxygen and run again.",
            file=sys.stderr,
        )
        return 1
    try:
        version = read_version()
    except ValueError as error:
        print(f"gen_api_docs.py: {error}", file=sys.stderr)
        return 1

    header = find_version_header(version)
    if header is None:
        print(
            "gen_api_docs.py: no generated mosaic/base/version.hpp for this version under build/; "
            "configure a preset first to include it."
        )

    OUTPUT_DIR.mkdir(parents=True, exist_ok=True)
    result = subprocess.run(
        [doxygen, "-"],
        input=build_config(version, header),
        encoding="utf-8",
        cwd=ROOT,
        check=False,
    )
    if result.returncode == 0:
        print(f"gen_api_docs.py: wrote {OUTPUT_DIR / 'html' / 'index.html'}")
    return result.returncode


if __name__ == "__main__":
    raise SystemExit(main())
