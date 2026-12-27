#!/usr/bin/env python3
"""Render the golden frames with mosaic_tests and compare them with tests/golden.

The references depend on the renderer, taken from the device line the tests log. A software
rasterizer has its own set, tests/golden/<renderer>/, and is never compared with another; hardware
GPUs share the set directly in tests/golden.

Exit status: 0 match, 1 failure, 77 skipped (no Vulkan device or no cooked shaders). --update
renders and overwrites the references instead of comparing; look at them before committing.
"""

import argparse
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

sys.dont_write_bytecode = True

from compare_images import compare

ROOT = Path(__file__).resolve().parent.parent
REFERENCES = ROOT / "tests" / "golden"
SCENES = ("forward3d", "renderer2d")
SKIP_CODE = 77
SKIP_MARKER = "skipped.txt"
# The line vk_rhi_device.cpp logs for the device it picked.
DEVICE_RE = re.compile(r"GPU '(?P<name>.*)' \((?P<type>\w+), vendor 0x")


def renderer_of(log: str) -> str | None:
    """The reference set the device in a test log needs: "lavapipe", "hardware" or None."""
    match = DEVICE_RE.search(log)
    if not match:
        return None
    if match["name"].startswith("llvmpipe"):
        return "lavapipe"
    return "cpu" if match["type"] == "cpu" else "hardware"


def references_for(renderer: str) -> Path:
    return REFERENCES if renderer == "hardware" else REFERENCES / renderer


def check(output: Path, references: Path, update: bool, *, strict: bool = False) -> int:
    """Judges what the renderer left in output."""
    marker = output / SKIP_MARKER
    if marker.is_file():
        reason = marker.read_text(encoding="utf-8").strip()
        if strict:
            print(f"FAIL: golden frames skipped in strict mode: {reason}", file=sys.stderr)
            return 1
        print(f"SKIP: golden frames: {reason}")
        return SKIP_CODE
    failures = []
    for scene in SCENES:
        rendered = output / f"{scene}.png"
        reference = references / f"{scene}.png"
        if not rendered.is_file():
            failures.append(f"{scene}: the test run produced no image")
        elif update:
            references.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(rendered, reference)
            print(f"updated {reference}")
        elif not reference.is_file():
            failures.append(
                f"{scene}: no reference {reference}. Look at {rendered}; if it is right, copy it "
                "there or run python scripts/golden_frames.py --update on this renderer"
            )
        elif failure := compare(reference, rendered):
            failures.append(failure)
    for failure in failures:
        print(f"FAIL: {failure}", file=sys.stderr)
    if not failures and not update:
        print(f"PASS: {len(SCENES)} golden frames match")
    return 1 if failures else 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--preset", default="win-mingw-debug", help="preset whose tests to run")
    parser.add_argument("--tests", type=Path, help="mosaic_tests executable (overrides --preset)")
    parser.add_argument("--output", type=Path, help="directory for the rendered frames")
    parser.add_argument("--update", action="store_true", help="overwrite the references")
    parser.add_argument(
        "--strict",
        action="store_true",
        help="fail instead of skipping when no renderer/shaders are available",
    )
    args = parser.parse_args()
    strict = args.strict or os.environ.get("MOSAIC_GOLDEN_STRICT", "").lower() in {
        "1",
        "true",
        "yes",
    }

    suffix = ".exe" if sys.platform == "win32" else ""
    tests = (args.tests or ROOT / "build" / args.preset / "bin" / f"mosaic_tests{suffix}").resolve()
    if not tests.is_file():
        print(f"FAIL: build the tests first: {tests}", file=sys.stderr)
        return 1
    output = (args.output or ROOT / "build" / args.preset / "golden-output").resolve()
    shutil.rmtree(output, ignore_errors=True)
    output.mkdir(parents=True)

    command = [str(tests), "--no-intro", "--no-version", "--source-file=*test_golden_frames.cpp"]
    environment = dict(os.environ, MOSAIC_GOLDEN_OUTPUT=str(output))
    run = subprocess.run(
        command,
        cwd=tests.parent,
        env=environment,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        encoding="utf-8",
        errors="replace",
    )
    print(run.stdout, end="", flush=True)
    if run.returncode:
        print("FAIL: rendering the golden frames failed", file=sys.stderr)
        return 1
    renderer = renderer_of(run.stdout)
    if renderer is None and not (output / SKIP_MARKER).is_file():
        print("FAIL: the test log names no GPU, so no reference set applies", file=sys.stderr)
        return 1
    if renderer:
        print(f"renderer: {renderer}")
    return check(output, references_for(renderer or "hardware"), args.update, strict=strict)


if __name__ == "__main__":
    sys.exit(main())
