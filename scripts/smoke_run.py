#!/usr/bin/env python3
"""Run a Mosaic graphical sample for a bounded frame count and validate clean shutdown."""

import argparse
import re
import subprocess
import sys
import time
from pathlib import Path
from tempfile import mkdtemp

sys.dont_write_bytecode = True

from _common import PRESETS, ROOT, SAMPLE_BINARIES

TROUBLE = re.compile(
    r"VUID-|Vulkan-Validation|\[Error\]|\bFATAL\b|assertion failed|unhandled exception",
    re.IGNORECASE,
)


def main() -> int:
    graphics_presets = [name for name, info in PRESETS.items() if info.graphics]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--preset",
        choices=list(PRESETS.keys()),
        default="win-mingw-debug" if "win-mingw-debug" in graphics_presets else next(iter(PRESETS)),
    )
    parser.add_argument(
        "--target",
        choices=list(SAMPLE_BINARIES),
        default="mosaic_vulkan_sandbox",
        help="Graphical sample executable to run",
    )
    parser.add_argument(
        "--build-dir", type=Path, help="override the preset build directory under build/"
    )
    parser.add_argument(
        "--frames", type=int, default=180, help="frame limit (default: 180)"
    )
    parser.add_argument(
        "--timeout", type=int, default=120, help="total time limit in seconds"
    )
    parser.add_argument("--screenshot", type=Path, help="write one rendered frame as PNG")
    parser.add_argument(
        "--screenshot-frame", type=int, help="frame to capture (default: 60)"
    )
    args = parser.parse_args()

    if args.frames < 1 or args.timeout < 1:
        parser.error("timeout and frames must be positive")
    if args.screenshot_frame is not None and not args.screenshot:
        parser.error("--screenshot-frame needs --screenshot")
    if args.screenshot:
        frame = 60 if args.screenshot_frame is None else args.screenshot_frame
        if not 0 <= frame < args.frames:
            parser.error("the screenshot frame must be below --frames")

    build_root = (ROOT / "build").resolve()
    build = (args.build_dir or (build_root / args.preset)).resolve()
    if not build.is_relative_to(build_root):
        parser.error("the build directory must be under build/")

    suffix = ".exe" if sys.platform == "win32" else ""
    binary = build / "bin" / f"{args.target}{suffix}"
    if not binary.is_file():
        parser.error(f"build the sample first: {binary}")

    output = Path(mkdtemp(prefix="smoke-", dir=build)) / "console.log"
    deadline = time.monotonic() + args.timeout

    try:
        with output.open("w", encoding="utf-8") as stream:
            command = [str(binary), "--max-frames", str(args.frames)]
            if args.screenshot:
                shot = args.screenshot.resolve()  # the sample runs in its own directory
                shot.unlink(missing_ok=True)
                command += ["--screenshot", str(shot), "--screenshot-frame", str(frame)]
            process = subprocess.Popen(
                command,
                cwd=binary.parent,
                stdout=stream,
                stderr=subprocess.STDOUT,
            )
            try:
                process.wait(timeout=max(0, deadline - time.monotonic()))
            finally:
                if process.poll() is None:
                    process.kill()
                    process.wait()

        if process.returncode:
            raise RuntimeError(f"{args.target} exited {process.returncode}")
        console = output.read_text(encoding="utf-8", errors="replace")
        # Loader messages describe layers installed on this machine, not the sample.
        failure = next(
            (
                line
                for line in console.splitlines()
                if TROUBLE.search(line) and "[Loader Message]" not in line
            ),
            None,
        )
        if failure:
            raise RuntimeError(failure)
        if args.screenshot and not args.screenshot.is_file():
            raise RuntimeError(f"no screenshot was written to {args.screenshot}")
    except (OSError, RuntimeError, subprocess.TimeoutExpired) as error:
        print(f"FAIL: {error} | {output.relative_to(ROOT)}", file=sys.stderr)
        return 1

    print(f"PASS: {args.preset} | {args.target} | {args.frames} frames | clean shutdown")
    return 0


if __name__ == "__main__":
    sys.exit(main())
