#!/usr/bin/env python3
"""Fail if any first-party C++ source deviates from .clang-format.

Usage:
    python scripts/check_format.py          # check (CI gate)
    python scripts/check_format.py --fix    # reformat in place

Checks first-party .cpp/.hpp/.h files.
.inl files (hand-aligned X-macro tables) and vendor/ are excluded via
.clang-format-ignore, which clang-format >= 18 honours natively; the
directory list below just avoids feeding it thousands of vendor paths.
"""

import argparse
import re
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DIRS = [
    "editor/samples",
    "editor/src",
    "editor/tests",
    "engine/src",
    "engine/include",
    "tests",
    "tools",
    "examples",
    "templates",
]
EXTS = {".cpp", ".hpp", ".h"}


def collect_files() -> list[Path]:
    files: list[Path] = []
    for d in DIRS:
        base = ROOT / d
        if not base.is_dir():
            continue
        files.extend(
            p
            for p in base.rglob("*")
            if p.suffix in EXTS
            and p.is_file()
            and "build" not in p.relative_to(base).parts
        )
    return sorted(files)


def run_batched(prefix, files, batch=100):
    """Invoke clang-format in file-count batches so the command line stays under the
    Windows CreateProcess ~32 KB limit — a single call spanning the whole first-party tree
    overflows it (FileNotFoundError: [WinError 206]). Aggregates return code + stderr.
    Explicit UTF-8: clang-format echoes source lines (em-dashes etc.); the Windows locale
    codepage would throw mid-read and lose stderr."""
    returncode = 0
    stderr_parts = []
    for i in range(0, len(files), batch):
        chunk = files[i : i + batch]
        proc = subprocess.run(
            [*prefix, *map(str, chunk)],
            cwd=ROOT,
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
        )
        stderr_parts.append(proc.stderr)
        if proc.returncode != 0:
            returncode = proc.returncode
    return returncode, "".join(stderr_parts)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument(
        "--fix", action="store_true", help="reformat instead of checking"
    )
    args = parser.parse_args()

    files = collect_files()
    if not files:
        print("check_format: no files found?", file=sys.stderr)
        return 1

    if shutil.which("clang-format") is None:
        print("check_format: clang-format was not found on PATH", file=sys.stderr)
        return 1

    # Dry-run first in both modes so --fix can report (and touch) only the
    # files that actually deviate, instead of claiming every checked file
    # was "reformatted".
    returncode, stderr = run_batched(["clang-format", "--dry-run", "-Werror"], files)

    # clang-format prints "<path>:<line>:<col>: warning ..." per violation; summarize
    # per file. The non-greedy match keeps Windows drive letters ("D:\...") intact.
    bad = sorted(
        {
            m.group(1)
            for line in stderr.splitlines()
            if (m := re.match(r"(.+?):\d+:\d+: ", line))
        }
    )

    if returncode != 0 and not args.fix:
        print(stderr[:4000], file=sys.stderr)
        print(
            f"check_format: {len(bad)} file(s) not clang-format clean. "
            "Run: python scripts/check_format.py --fix",
            file=sys.stderr,
        )
        return 1

    if args.fix:
        if bad:
            fixed_code, fixed_stderr = run_batched(["clang-format", "-i"], bad)
            if fixed_code:
                print(fixed_stderr[:4000], file=sys.stderr)
                return 1
        elif returncode:
            print(stderr[:4000], file=sys.stderr)
            return 1
        print(f"check_format: {len(bad)} of {len(files)} files reformatted.")
    else:
        print(f"check_format: {len(files)} files clean.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
