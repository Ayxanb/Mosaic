#!/usr/bin/env python3
"""Package a built Mosaic sample with executable-relative content and license notices."""

import argparse
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

sys.dont_write_bytecode = True

from _common import PRESETS, ROOT, SAMPLE_BINARIES, SAMPLE_CONTENT

# Samples whose CMake stages mods into bin/content/mods.
SAMPLES_WITH_MODS = {"mosaic_fps_sample"}


def package_inputs(source: Path, target: str, suffix: str) -> list[Path]:
    """Build outputs under bin/ that belong to one sample: its executable, the engine pack, its
    own content and its example mods."""
    inputs = [
        source / f"{target}{suffix}",
        source / "content" / "engine",
    ]
    if target in SAMPLES_WITH_MODS:
        inputs.append(source / "content" / "mods")
    if content := SAMPLE_CONTENT[target]:
        inputs.append(source / "content" / content)
    return inputs


def copy_inputs(source: Path, destination: Path, inputs: list[Path]) -> None:
    for path in inputs:
        output = destination / path.relative_to(source)
        output.parent.mkdir(parents=True, exist_ok=True)
        if path.is_dir():
            # Source model formats never ship: a cooked .glb replaces them.
            shutil.copytree(path, output, ignore=shutil.ignore_patterns("*.d", "*.fbx", "*.obj"))
        else:
            shutil.copy2(path, output)


def main() -> int:
    graphics_presets = [name for name, info in PRESETS.items() if info.graphics]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--preset",
        choices=graphics_presets,
        default="win-mingw-shipping" if "win-mingw-shipping" in graphics_presets else graphics_presets[0],
    )
    parser.add_argument(
        "--target",
        choices=list(SAMPLE_BINARIES),
        default="mosaic_vulkan_sandbox",
        help="Sample executable target to package",
    )
    parser.add_argument("--no-build", action="store_true")
    args = parser.parse_args()

    if not args.no_build:
        result = subprocess.run(
            [
                sys.executable,
                "scripts/verify.py",
                "--build-only",
                "--preset",
                args.preset,
                "--target",
                args.target,
                # Staged by their own targets, which not every sample depends on.
                "--target",
                "mosaic_slang_shaders",
                "--target",
                "mosaic_copy_assets",
            ],
            cwd=ROOT,
        )
        if result.returncode:
            return result.returncode

    suffix = ".exe" if sys.platform == "win32" else ""
    source = ROOT / "build" / args.preset / "bin"
    destination = ROOT / "build" / "packages" / args.preset / args.target
    expected = package_inputs(source, args.target, suffix)
    for path in expected:
        if not path.exists():
            parser.error(f"missing build output: {path}")

    package_root = (ROOT / "build" / "packages").resolve()
    if not destination.resolve().is_relative_to(package_root):
        parser.error("package destination escapes build/packages")
    if destination.exists():
        shutil.rmtree(destination)
    destination.mkdir(parents=True)

    copy_inputs(source, destination, expected)

    for name in ("LICENSE", "THIRD_PARTY_LICENSES.md"):
        if not (ROOT / name).is_file():
            parser.error(f"missing license notice: {name}")
        shutil.copy2(ROOT / name, destination / name)

    if sys.platform == "win32":
        readobj = shutil.which("llvm-readobj")
        if not readobj:
            parser.error("llvm-readobj is required to inspect Windows PE package dependencies")
        queue = list(destination.glob("*.exe")) + list(destination.glob("*.dll"))
        seen: set[str] = set()
        system = Path(os.environ.get("SystemRoot", r"C:\Windows")) / "System32"
        search = [source, Path(readobj).parent] + [
            Path(entry) for entry in os.environ.get("PATH", "").split(os.pathsep) if entry
        ]
        while queue:
            binary = queue.pop()
            if binary.name.lower() in seen:
                continue
            seen.add(binary.name.lower())
            dump = subprocess.run(
                [readobj, "--coff-imports", str(binary)],
                capture_output=True,
                text=True,
                check=True,
            ).stdout
            for name in re.findall(r"Name: (\S+\.dll)", dump, re.IGNORECASE):
                target = destination / name
                if (
                    target.exists()
                    or (system / name).exists()
                    or name.lower().startswith(("api-ms-", "ext-ms-"))
                ):
                    continue
                dependency = next(
                    (path / name for path in search if (path / name).is_file()), None
                )
                if dependency is None:
                    parser.error(f"unresolved runtime dependency: {name}")
                shutil.copy2(dependency, target)
                queue.append(target)

    print(f"Package: {destination}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
