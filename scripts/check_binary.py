#!/usr/bin/env python3
"""Inspect a Shipping or Headless executable and its dynamic dependencies."""

import argparse
import re
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BINARIES = {"ship": "mosaic_vulkan_sandbox", "headless": "mosaic_headless"}
PLATFORM = "win-mingw" if sys.platform == "win32" else "linux-vulkan"
PRESET = {
    "ship": f"{PLATFORM}-shipping",
    "headless": "win-mingw-headless" if sys.platform == "win32" else "linux-gcc14-headless",
}
# Lowercase parts of demangled symbols. scripts/tests/test_check_binary.py checks that the engine
# still declares the names under mosaic::, so that a rename cannot turn a check off.
DEVELOPMENT = ("assimp", "tracy", "mosaic::platform::filewatcher")
HEADLESS = (
    "vulkan",
    "vkcreate",
    "vma",
    "sdl_",
    "ma_device_",
    "ma_engine_",
    "dtnavmesh",
    "rcheightfield",
    "mosaic::rhi::rhidevice::",
    "mosaic::gfx::rendercontext::",
    "mosaic::gfx::shaderhotreloader::",
    "mosaic::gfx_2d::renderer2dpass::",
    "mosaic::gfx_3d::gpuscene::",
    "mosaic::anim_gfx::gpuskinnedmesh::",
)


def embedded_path(data: bytes, paths: set[str]) -> str | None:
    """The whole string around the first of the paths in the data, to tell where it came from."""
    for path in sorted(paths):
        for encoding in ("utf-8", "utf-16-le"):
            start = data.find(path.encode(encoding))
            if start >= 0:
                text = data[start : start + 1024].decode(encoding, "replace")
                return text.split("\0", 1)[0][:300]
    return None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("profile", choices=BINARIES)
    parser.add_argument("binary", nargs="?", type=Path)
    parser.add_argument("--require-link-map", action="store_true")
    args = parser.parse_args()
    profile = args.profile
    suffix = ".exe" if sys.platform == "win32" else ""
    binary = args.binary or ROOT / "build" / PRESET[profile] / "bin" / (
        BINARIES[profile] + suffix
    )
    if not binary.is_file():
        parser.error(f"binary not found: {binary}")
    nm = shutil.which("llvm-nm") or shutil.which("nm")
    if not nm:
        parser.error("llvm-nm or nm is required")

    try:
        symbols = inspect(nm, "--demangle", binary)
        data = binary.read_bytes()
        if data.startswith(b"MZ"):
            imports = read_dependencies("llvm-readobj", "--coff-imports", binary)
        elif data.startswith(b"\x7fELF"):
            if shutil.which("llvm-readobj"):
                imports = read_dependencies("llvm-readobj", "--needed-libs", binary)
            else:
                imports = read_dependencies("readelf", "--dynamic", binary)
        elif data[:4] in MACHO_MAGICS:
            imports = read_dependencies("otool", "-L", binary)
        else:
            raise RuntimeError("Unknown executable format")
    except (OSError, RuntimeError) as error:
        print(f"FAIL: {error}", file=sys.stderr)
        return 1

    headless = profile == "headless"
    forbidden_symbols = DEVELOPMENT + HEADLESS if headless else DEVELOPMENT
    failures = [
        f"forbidden symbol: {token}" for token in forbidden_symbols if token in symbols
    ]
    library_pattern = r"[^\s\[\]()]+\.(?:dll|dylib|so(?:\.[\d.]+)?)\b"
    for dependency in sorted(set(re.findall(library_pattern, imports))):
        name = Path(dependency).name
        if (
            name.removeprefix("lib").split(".", 1)[0] in {"engine", "minimal_game"}
            or "assimp" in name
            or "tracy" in name
            or (headless and ("sdl3" in name or "vulkan" in name))
        ):
            failures.append(f"forbidden dynamic dependency: {dependency}")

    if any(
        marker in data
        for marker in (b"Tracy Profiler", b"tracy::Profiler", b"TRACY_PORT")
    ):
        failures.append("Tracy client data present")
    link_map = binary.with_suffix(".map")
    if link_map.is_file():
        inputs = link_map.read_text(errors="replace").lower()
        if any(
            marker in inputs
            for marker in ("vendor_tracy", "tracyclient.cpp", "profiler.cpp")
        ):
            failures.append("Tracy object retained in link map")
    elif args.require_link_map:
        failures.append(f"missing link map: {link_map}")

    found = embedded_path(data, {str(ROOT), ROOT.as_posix()})
    if found:
        failures.append(f"absolute source directory embedded in executable: {found}")

    for failure in failures:
        print(f"FAIL: {failure}", file=sys.stderr)
    if not failures:
        print(f"PASS: {profile} | {binary.name} | {len(data) / (1024 * 1024):.2f} MiB")
    return int(bool(failures))


MACHO_MAGICS = {
    b"\xfe\xed\xfa\xce",
    b"\xce\xfa\xed\xfe",
    b"\xfe\xed\xfa\xcf",
    b"\xcf\xfa\xed\xfe",
    b"\xca\xfe\xba\xbe",
    b"\xbe\xba\xfe\xca",
    b"\xca\xfe\xba\xbf",
    b"\xbf\xba\xfe\xca",
}


def read_dependencies(name, option, binary):
    tool = shutil.which(name)
    if not tool:
        raise RuntimeError(f"{name} is required to inspect this executable format")
    return inspect(tool, option, binary)


def inspect(tool, option, binary):
    result = subprocess.run(
        [tool, option, str(binary)],
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
    )
    if result.returncode:
        raise RuntimeError(
            f"{Path(tool).name} exited {result.returncode}: {result.stderr.strip()}"
        )
    return result.stdout.lower()


if __name__ == "__main__":
    sys.exit(main())
