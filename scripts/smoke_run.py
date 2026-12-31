#!/usr/bin/env python3
"""Run a Mosaic graphical sample for a bounded frame count and validate clean shutdown."""

import argparse
import ctypes
import re
import statistics
import subprocess
import sys
import time
from pathlib import Path
from tempfile import mkdtemp

sys.dont_write_bytecode = True

from _common import PRESETS, ROOT, SAMPLE_BINARIES
from compare_images import read_png
from verify_sdk import is_blank, player_environment

TROUBLE = re.compile(
    r"VUID-|Vulkan-Validation|\[Error\]|\bFATAL\b|assertion failed|unhandled exception",
    re.IGNORECASE,
)


class _MemoryCounters(ctypes.Structure):
    """PROCESS_MEMORY_COUNTERS of the Windows API."""

    _fields_ = [("cb", ctypes.c_ulong), ("PageFaultCount", ctypes.c_ulong)] + [
        (name, ctypes.c_size_t)
        for name in (
            "PeakWorkingSetSize",
            "WorkingSetSize",
            "QuotaPeakPagedPoolUsage",
            "QuotaPagedPoolUsage",
            "QuotaPeakNonPagedPoolUsage",
            "QuotaNonPagedPoolUsage",
            "PagefileUsage",
            "PeakPagefileUsage",
        )
    ]


def private_memory_mb(process: subprocess.Popen) -> float | None:
    """Memory that only this process uses, or None once it has ended."""
    if sys.platform == "win32":
        counters = _MemoryCounters(cb=ctypes.sizeof(_MemoryCounters))
        query = ctypes.windll.kernel32.K32GetProcessMemoryInfo
        query.argtypes = (ctypes.c_void_p, ctypes.c_void_p, ctypes.c_ulong)
        if process.poll() is not None or not query(
            int(process._handle), ctypes.byref(counters), counters.cb
        ):
            return None
        return counters.PagefileUsage / 2**20
    try:
        status = Path(f"/proc/{process.pid}/status").read_text(encoding="ascii")
    except OSError:
        return None
    sizes = re.findall(r"^(?:RssAnon|VmSwap):\s+(\d+) kB", status, re.MULTILINE)
    return sum(map(int, sizes)) / 2**10 if sizes else None


def memory_growth_mb(samples: list[float]) -> float:
    """Growth after warm-up: the last fifth of the run against the second fifth."""
    fifth = len(samples) // 5
    if fifth < 2:
        raise RuntimeError(f"only {len(samples)} memory samples: run for more --frames")
    return statistics.median(samples[-fifth:]) - statistics.median(samples[fifth : 2 * fifth])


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
        "--package",
        action="store_true",
        help="run the package made by package_release.py, without the toolchain on the search path",
    )
    parser.add_argument(
        "--frames", type=int, default=180, help="frame limit (default: 180)"
    )
    parser.add_argument(
        "--timeout", type=int, default=120, help="total time limit in seconds"
    )
    parser.add_argument(
        "--max-growth-mb",
        type=float,
        help="fail if private memory grows by more than this after warm-up; for long runs",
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
    folder = build_root / "packages" / args.preset / args.target if args.package else build / "bin"
    binary = folder / f"{args.target}{suffix}"
    if not binary.is_file():
        parser.error(f"{'package' if args.package else 'build'} the sample first: {binary}")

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
                env=player_environment() if args.package else None,
            )
            memory: list[float] = []
            try:
                while process.poll() is None and args.max_growth_mb is not None:
                    if time.monotonic() > deadline:
                        break
                    if (used := private_memory_mb(process)) is not None:
                        memory.append(used)
                    time.sleep(0.5)
                process.wait(timeout=max(0, deadline - time.monotonic()))
            finally:
                if process.poll() is None:
                    process.kill()
                    process.wait()

        if process.returncode:
            raise RuntimeError(f"{args.target} exited {process.returncode}")
        if args.max_growth_mb is not None:
            growth = memory_growth_mb(memory)
            print(f"memory: {memory[-1]:.1f} MB at the end, {growth:+.1f} MB after warm-up")
            if growth > args.max_growth_mb:
                raise RuntimeError(f"memory grew by {growth:.1f} MB after warm-up")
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
        if args.screenshot and is_blank(read_png(args.screenshot)):
            raise RuntimeError("the sample drew nothing: its screenshot has a single color")
    except (OSError, RuntimeError, subprocess.TimeoutExpired) as error:
        print(f"FAIL: {error} | {output.relative_to(ROOT)}", file=sys.stderr)
        return 1

    print(f"PASS: {args.preset} | {args.target} | {args.frames} frames | clean shutdown")
    return 0


if __name__ == "__main__":
    sys.exit(main())
