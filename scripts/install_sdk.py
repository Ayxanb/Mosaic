#!/usr/bin/env python3
"""Cleanly install a built Mosaic SDK preset into a target prefix without stale files."""

from __future__ import annotations

import argparse
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True

from _common import PRESETS, ROOT, BuildLockTimeoutError, acquire_build_lock
import verify_sdk

NOTICES = ("LICENSE", "THIRD_PARTY_LICENSES.md", "CHANGELOG.md")


def install_sdk(preset: str, prefix: Path, *, verify: bool = False) -> None:
    build = ROOT / "build" / preset
    if not (build / "CMakeCache.txt").is_file():
        raise FileNotFoundError(f"Preset '{preset}' is not configured/built at {build}")

    prefix = prefix.resolve()
    prefix.parent.mkdir(parents=True, exist_ok=True)

    with tempfile.TemporaryDirectory(dir=prefix.parent, prefix=".mosaic-sdk-stage-") as tmp_str:
        tmp = Path(tmp_str)
        stage = tmp / "sdk"
        subprocess.run(
            ["cmake", "--install", str(build), "--prefix", str(stage)],
            check=True,
        )
        for pkgconfig in stage.glob("lib*/pkgconfig"):
            shutil.rmtree(pkgconfig)
        for name in NOTICES:
            src = ROOT / name
            if src.is_file():
                shutil.copy2(src, stage / name)

        backup = tmp / "old"
        if prefix.exists():
            prefix.rename(backup)
        stage.rename(prefix)

    if verify:
        with tempfile.TemporaryDirectory(dir=build, prefix="sdk-install-verify-") as work_str:
            verify_sdk.verify_prefix(prefix, build, Path(work_str))

    print(f"[install_sdk] Installed clean SDK from '{preset}' to {prefix}")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--preset", default="win-mingw-debug", choices=sorted(PRESETS))
    parser.add_argument("--prefix", required=True, type=Path, help="Destination SDK directory")
    parser.add_argument("--verify", action="store_true", help="Run verify_sdk against prefix")
    args = parser.parse_args()

    try:
        with acquire_build_lock():
            install_sdk(args.preset, args.prefix, verify=args.verify)
    except (BuildLockTimeoutError, FileNotFoundError, subprocess.CalledProcessError) as error:
        print(f"[install_sdk][ERROR] {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
