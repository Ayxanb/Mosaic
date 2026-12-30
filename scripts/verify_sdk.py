#!/usr/bin/env python3
"""Build and run external consumers against an installed SDK.

By default the preset's build is installed and the prefix moved first; --prefix takes a ready one.
"""

import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True

from compare_images import Image, read_png  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
CONSUMERS_DIR = ROOT / "tests" / "sdk_consumers"
TEMPLATES_DIR = ROOT / "templates"

# Consumer directory -> SDK feature flags it needs.
CONSUMERS: dict[str, tuple[str, ...]] = {
    "headless": (),
    "gfx_2d": ("GFX", "GFX_2D"),
    "gfx_3d": ("GFX", "GFX_3D", "SLANG_SHADERS"),
    "physics": ("PHYSICS",),
    "audio": ("AUDIO",),
    "standalone": ("STANDALONE", "SLANG_SHADERS"),
    "mosaic-starter": (),
    "mosaic-game": ("GFX", "GFX_2D", "GFX_3D", "INPUT", "PHYSICS", "SLANG_SHADERS", "UI"),
}

CONSUMER_SOURCES: dict[str, Path] = {
    "mosaic-starter": TEMPLATES_DIR / "mosaic-starter",
    "mosaic-game": TEMPLATES_DIR / "mosaic-game",
}

CONSUMER_EXES: dict[str, str] = {
    "mosaic-starter": "mosaic_starter",
    "mosaic-game": "mosaic_game",
}

# Consumers that are also installed as a player would get them, and run there.
SHIPPED = ("standalone", *CONSUMER_SOURCES)

# Consumers that open a window. They end by themselves and save a screenshot with WINDOWED_ARGS.
WINDOWED = ("mosaic-game",)
WINDOWED_ARGS = ("--max-frames", "30", "--screenshot", "shot.png", "--screenshot-frame", "20")


def consumer_source(name: str) -> Path:
    return CONSUMER_SOURCES.get(name, CONSUMERS_DIR / name)


def consumer_binary(name: str) -> str:
    return CONSUMER_EXES.get(name, "consumer")


def run(*args, cwd=None, path_prefix=None):
    env = os.environ.copy()
    if path_prefix:
        env["PATH"] = os.pathsep.join((str(path_prefix), env.get("PATH", "")))
    if cwd:
        env.update(TMPDIR=str(cwd), TEMP=str(cwd), TMP=str(cwd))
    subprocess.run(args, check=True, cwd=cwd, env=env, timeout=900)


def install_stage(build: Path, stage: Path) -> None:
    """Install a build tree into a new staging directory that will be moved or archived."""
    run("cmake", "--install", build, "--prefix", stage)
    # The pkg-config files of fetched dependencies name the configure-time install prefix, so they
    # are wrong in a relocatable SDK, which is consumed through CMake.
    for directory in stage.glob("lib*/pkgconfig"):
        shutil.rmtree(directory)


def installed_features(prefix: Path) -> set[str]:
    """Names of the MOSAIC_ENABLE_* flags the installed package config turns on."""
    configs = sorted(prefix.glob("**/MosaicConfig.cmake"))
    if not configs:
        raise FileNotFoundError(f"no MosaicConfig.cmake under {prefix}")
    text = configs[0].read_text(encoding="utf-8")
    return set(re.findall(r"^set\(MOSAIC_ENABLE_(\w+) ON\)", text, re.MULTILINE))


def select_consumers(features: set[str], has_cook: bool) -> list[str]:
    return [
        name
        for name, needed in CONSUMERS.items()
        if features.issuperset(needed) and (has_cook or "SLANG_SHADERS" not in needed)
    ]


def toolchain_args(build: Path) -> list[str]:
    """Configure arguments that give consumers the compilers and slangc of the SDK build."""
    cache = (build / "CMakeCache.txt").read_text(encoding="utf-8", errors="replace")
    values = dict(re.findall(r"^([A-Za-z_]\w*)(?::\w+)?=(.*)$", cache, re.MULTILINE))
    keys = ("CMAKE_C_COMPILER", "CMAKE_CXX_COMPILER", "CMAKE_BUILD_TYPE", "MOSAIC_SLANGC_EXECUTABLE")
    found = {key: values[key] for key in keys if values.get(key)}
    if "MOSAIC_SLANGC_EXECUTABLE" not in found:
        downloaded = sorted(build.glob("_deps/slang-*/bin/slangc*"))
        if downloaded:
            found["MOSAIC_SLANGC_EXECUTABLE"] = downloaded[-1].as_posix()
    return [f"-D{key}={value}" for key, value in found.items()]


def player_environment() -> dict[str, str]:
    """An environment like that of a player: no toolchain or SDK on the search path."""
    env = {k: v for k, v in os.environ.items() if k not in ("LD_LIBRARY_PATH", "VULKAN_SDK")}
    if os.name == "nt":
        root = os.environ.get("SystemRoot", r"C:\Windows")
        env["PATH"] = os.pathsep.join((rf"{root}\System32", root))
    else:
        env["PATH"] = "/usr/bin:/bin"
    return env


def is_blank(image: Image) -> bool:
    """Whether all pixels are the same."""
    return image.pixels == image.pixels[: image.channels] * (image.width * image.height)


def verify_shipped(name: str, out: Path, dist: Path, suffix: str, windowed: bool) -> None:
    """Install a built game as a player would get it, and run it there."""
    run("cmake", "--install", out, "--prefix", dist)
    program = dist / f"{consumer_binary(name)}{suffix}"
    for path in (program, dist / "content", dist / "licenses" / "mosaic" / "LICENSE"):
        if not path.exists():
            raise RuntimeError(f"{name}: the installed game lacks {path.relative_to(dist)}")
    if name in WINDOWED and not windowed:
        print("BUILT", name, "(run it with --windowed)", flush=True)
        return
    subprocess.run(
        (program, *(WINDOWED_ARGS if name in WINDOWED else ())),
        check=True,
        cwd=dist,
        env=player_environment(),
        timeout=300,
    )
    if name in WINDOWED and is_blank(read_png(dist / "shot.png")):
        raise RuntimeError(f"{name}: the game drew nothing: its screenshot has a single color")


def audit_sdk_layout(prefix: Path) -> list[str]:
    """Verify an installed SDK contains no pkgconfig, leaked vendor headers, or legacy/private libs."""
    errors: list[str] = []
    for pkgconfig in sorted(prefix.glob("lib*/pkgconfig")):
        errors.append(f"unexpected pkgconfig directory: {pkgconfig.relative_to(prefix).as_posix()}")

    leaked_headers = (
        "include/assimp",
        "include/Jolt",
        "include/nlohmann",
        "include/zlib.h",
        "include/zconf.h",
        "include/Recast.h",
        "include/DetourNavMesh.h",
        "include/meshoptimizer.h",
    )
    for rel in leaked_headers:
        if (prefix / rel).exists():
            errors.append(f"leaked vendor header/dir: {rel}")

    is_shared = any(prefix.glob("bin/*mosaic_base*.dll")) or any(
        prefix.glob("lib*/*mosaic_base*.so*")
    )
    # STATIC builds intentionally install SDL3 headers for SDL3::SDL3-static; SHARED SDKs must not.
    if is_shared and (prefix / "include" / "SDL3").exists():
        errors.append("leaked vendor header/dir in SHARED SDK: include/SDL3")
    lib_and_bin = [p for p in (*prefix.glob("lib*"), prefix / "bin") if p.is_dir()]
    for folder in lib_and_bin:
        for entry in sorted(folder.iterdir()):
            if not entry.is_file():
                continue
            low = entry.name.lower()
            rel = entry.relative_to(prefix).as_posix()
            if "mosaic_world" in low or "mosaic_graphics" in low:
                errors.append(f"legacy dissolved library leaked: {rel}")
            if is_shared and ("assimp" in low or "zlib" in low):
                errors.append(f"private vendor library leaked into SHARED SDK: {rel}")
            if is_shared and ("staticd." in low or "assimpd." in low):
                errors.append(f"debug-suffixed duplicate library leaked into SHARED SDK: {rel}")

    for cmake_file in sorted(prefix.glob("lib*/cmake/Mosaic/MosaicTargets*.cmake")):
        text = cmake_file.read_text(encoding="utf-8", errors="replace")
        if "vendor::" in text:
            errors.append(
                f"raw vendor:: target leaked in {cmake_file.relative_to(prefix).as_posix()}"
            )
    return errors


def verify_build_type_check(prefix: Path, project: Path, out: Path, toolchain: list[str]) -> None:
    """Check that find_package refuses a project of the other build type, and says why."""
    other = "Release" if "-DCMAKE_BUILD_TYPE=Debug" in toolchain else "Debug"
    result = subprocess.run(
        (
            "cmake",
            "-S",
            project,
            "-B",
            out,
            "-G",
            "Ninja",
            f"-DCMAKE_PREFIX_PATH={prefix}",
            "-DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF",
            *toolchain,
            f"-DCMAKE_BUILD_TYPE={other}",
        ),
        capture_output=True,
        text=True,
        timeout=300,
    )
    if result.returncode == 0 or "This Mosaic SDK is" not in result.stderr:
        raise RuntimeError(f"a {other} project was not refused:\n{result.stderr}")
    print("PASS refuses a", other, "project", flush=True)


def verify_prefix(
    prefix: Path,
    build: Path,
    work: Path,
    selected: list[str] | None = None,
    windowed: bool = False,
) -> None:
    """Build and run the consumers against an installed SDK.

    build is the build tree the SDK was installed from; it only supplies the compilers and slangc.
    Consumer sources and build trees go under work, which should be outside prefix.
    """
    layout_errors = audit_sdk_layout(prefix)
    if layout_errors:
        raise RuntimeError(
            "SDK layout audit failed:\n  - " + "\n  - ".join(layout_errors)
        )
    suffix = ".exe" if os.name == "nt" else ""
    features = installed_features(prefix)
    names = select_consumers(features, (prefix / "bin" / f"mosaic-cook{suffix}").is_file())
    if selected:
        missing = [name for name in selected if name not in names]
        if missing:
            raise ValueError(f"this SDK lacks the features of: {', '.join(missing)}")
        names = selected
    for name in CONSUMERS:
        if name not in names:
            print("SKIP", name, "(not selected)" if selected else "(not in this SDK)", flush=True)

    toolchain = toolchain_args(build)
    for name in names:
        # Copied out of the repository so that nothing but the prefix can satisfy them.
        project = work / "src" / name
        shutil.copytree(consumer_source(name), project)
        if name == "headless":
            shutil.copy2(ROOT / "examples" / "headless" / "main.cpp", project / "main.cpp")
        out = work / f"build-{name}"
        run(
            "cmake",
            "-S",
            project,
            "-B",
            out,
            "-G",
            "Ninja",
            f"-DCMAKE_PREFIX_PATH={prefix}",
            "-DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF",
            *toolchain,
        )
        run("cmake", "--build", out, "--parallel", "3")
        if name in SHIPPED:
            verify_shipped(name, out, work / f"dist-{name}", suffix, windowed)
        else:
            # A SHARED SDK keeps its DLLs in bin/; elsewhere the build RPATH finds them.
            run(out / f"{consumer_binary(name)}{suffix}", cwd=out, path_prefix=prefix / "bin")
        print("PASS", name, flush=True)
    if names:
        verify_build_type_check(prefix, work / "src" / names[0], work / "build-other", toolchain)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--preset", default="linux-gcc14-debug")
    parser.add_argument(
        "--prefix",
        type=Path,
        help="verify this installed SDK as it is, instead of installing the preset and moving it",
    )
    parser.add_argument(
        "--consumer",
        action="append",
        choices=CONSUMERS,
        help="build only this consumer, repeatable (default: all the SDK's features allow)",
    )
    parser.add_argument(
        "--windowed",
        action="store_true",
        help="also run the consumers that open a window; needs a display and a Vulkan device",
    )
    args = parser.parse_args()
    build = ROOT / "build" / args.preset
    if not (build / "CMakeCache.txt").exists():
        parser.error("Build the selected preset first")
    if args.prefix and not args.prefix.is_dir():
        parser.error(f"no SDK at {args.prefix}")
    with tempfile.TemporaryDirectory(dir=build, prefix="sdk-test-") as scratch:
        temp = Path(scratch)
        if args.prefix:
            prefix = args.prefix.resolve()
        else:
            stage, prefix = temp / "stage", temp / "moved SDK"
            install_stage(build, stage)
            stage.rename(prefix)
        try:
            verify_prefix(prefix, build, temp, args.consumer, args.windowed)
        except ValueError as error:
            parser.error(str(error))


if __name__ == "__main__":
    main()
