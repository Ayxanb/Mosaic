#!/usr/bin/env python3
"""Run contributor checks, build targets, and verify CMake presets."""

import argparse
import contextlib
import os
import shutil
import subprocess
import sys
import time
from collections import deque
from pathlib import Path
from tempfile import mkdtemp

sys.dont_write_bytecode = True

from _common import (
    PRESETS,
    ROOT,
    BuildLockTimeoutError,
    acquire_build_lock,
    default_jobs,
    default_preset,
    format_duration,
    needs_configure,
    parse_diagnostics,
)

SOURCE_CHECKS = {
    "format": ("check_format.py",),
    "layering": ("check_layering.py", "--strict", "all"),
    "comments": ("check_comments.py",),
    "docs": ("check_docs.py",),
    "tree": ("check_tree_hygiene.py",),
    "code": ("check_code_hygiene.py",),
    "python": ("-m", "unittest", "discover", "-s", "scripts/tests", "-v"),
    "firewall": ("check_header_firewall.py",),
}


def python_command(script, *args):
    return [sys.executable, f"scripts/{script}", *args]


def source_command(check):
    args = SOURCE_CHECKS[check]
    if args[0] == "-m":
        return [sys.executable, *args]
    return python_command(*args)


class Runner:
    def __init__(self, compact: bool, verbose: bool):
        root = ROOT / "build" / "verify"
        root.mkdir(parents=True, exist_ok=True)
        self.logs = Path(mkdtemp(prefix="run-", dir=root))
        temp = self.logs / "tmp"
        temp.mkdir()
        self.env = dict(os.environ, TEMP=str(temp), TMP=str(temp), TMPDIR=str(temp))
        self.compact = compact
        self.verbose = verbose
        self.total = 0
        self.failed = 0

    def run(self, label, command):
        self.total += 1
        log = self.logs / f"{label.replace('/', '-')}.log"
        started = time.monotonic()
        with log.open("w", encoding="utf-8") as output:
            output.write(f"{subprocess.list2cmdline(command)}\n\n")
            output.flush()
            try:
                if self.verbose:
                    with subprocess.Popen(
                        command,
                        cwd=ROOT,
                        env=self.env,
                        stdout=subprocess.PIPE,
                        stderr=subprocess.STDOUT,
                        text=True,
                        encoding="utf-8",
                        errors="replace",
                    ) as process:
                        for line in process.stdout:
                            output.write(line)
                            print(line, end="", flush=True)
                        code = process.wait()
                else:
                    code = subprocess.run(
                        command,
                        cwd=ROOT,
                        env=self.env,
                        stdout=output,
                        stderr=subprocess.STDOUT,
                    ).returncode
            except OSError as error:
                output.write(f"{error}\n")
                code = 1

        duration = time.monotonic() - started
        if code == 0:
            if not self.compact:
                print(f"[PASS] {label} ({format_duration(duration)})", flush=True)
        else:
            self.failed += 1
            print(
                f"[FAIL] {label} ({format_duration(duration)}, exit {code}) | {log.relative_to(ROOT).as_posix()}",
                file=sys.stderr,
                flush=True,
            )
            if not self.verbose:
                with log.open(encoding="utf-8", errors="replace") as output:
                    diagnostics = parse_diagnostics(
                        "".join(deque(output, maxlen=256)),
                        max_errors=40,
                    )
                for line in dict.fromkeys(
                    diagnostics.errors
                    + (
                        log.read_text(encoding="utf-8", errors="replace").splitlines()[
                            -40:
                        ]
                        if label.startswith("check/")
                        else diagnostics.raw_tail[-8:]
                    )
                ):
                    print(line[:500], file=sys.stderr)
        return code == 0


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    presets = parser.add_mutually_exclusive_group()
    presets.add_argument(
        "--preset", action="append", choices=PRESETS, help="repeat for multiple presets"
    )
    presets.add_argument(
        "--all",
        action="store_true",
        help="verify all maintained presets, including sanitizers",
    )
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument(
        "--checks-only",
        action="store_true",
        help="run source checks without configuring",
    )
    mode.add_argument("--build-only", action="store_true", help="configure and build")
    mode.add_argument(
        "--skip-checks",
        action="store_true",
        help="verify builds when source checks ran separately",
    )
    parser.add_argument(
        "--check",
        choices=SOURCE_CHECKS,
        action="append",
        help="select a source check, repeatable",
    )
    parser.add_argument(
        "--target",
        action="append",
        help="CMake build target, repeatable with --build-only",
    )
    parser.add_argument(
        "--test-regex", help="CTest name regex filter (-R) for focused test runs"
    )
    parser.add_argument(
        "--reconfigure", action="store_true", help="force CMake preset reconfiguration"
    )
    parser.add_argument(
        "--no-lock", action="store_true", help="bypass cross-session build lock"
    )
    parser.add_argument(
        "--lock-timeout",
        type=float,
        default=900.0,
        help="seconds to wait for active build lock",
    )
    parser.add_argument("--jobs", type=int, default=default_jobs())
    parser.add_argument(
        "--smoke", action="store_true", help="run the graphical sample after tests"
    )
    display = parser.add_mutually_exclusive_group()
    display.add_argument(
        "--compact",
        action="store_true",
        help="show a summary and short failure excerpts",
    )
    display.add_argument(
        "--verbose", action="store_true", help="stream subprocess output and keep logs"
    )
    args = parser.parse_args()
    if args.jobs < 1:
        parser.error("--jobs must be positive")
    if args.lock_timeout < 0:
        parser.error("--lock-timeout cannot be negative")
    if args.target and not args.build_only:
        parser.error("--target requires --build-only")
    if args.check and not args.checks_only:
        parser.error("--check requires --checks-only")
    if args.checks_only and (
        args.preset or args.all or args.smoke or args.reconfigure or args.test_regex
    ):
        parser.error(
            "--checks-only cannot select presets, reconfigure, filter CTest, or run smoke"
        )
    if args.build_only and (args.smoke or args.test_regex):
        parser.error(
            "--smoke and --test-regex require test execution (omit --build-only)"
        )

    compact = args.compact or (
        not args.verbose
        and (
            not sys.stdout.isatty()
            or os.environ.get("MOSAIC_COMPACT", "").lower() in {"1", "true", "yes"}
        )
    )
    runner = Runner(compact=compact, verbose=args.verbose)

    if not (args.skip_checks or args.build_only):
        if not compact:
            print("\n== Source checks ==", flush=True)
        for check in dict.fromkeys(args.check or SOURCE_CHECKS):
            if (
                check == "format"
                and not args.check
                and shutil.which("clang-format") is None
            ):
                print(
                    "[WARN] check/format skipped (clang-format not found on PATH)",
                    file=sys.stderr,
                    flush=True,
                )
                continue
            runner.run(f"check/{check}", source_command(check))

    if not args.checks_only:
        selected_presets = list(
            dict.fromkeys(PRESETS if args.all else args.preset or [default_preset()])
        )

        def notify_lock_wait(holder: dict[str, object]) -> None:
            pid = holder.get("pid", "?")
            held_presets = holder.get("presets", "")
            detail = f"PID {pid}" + (
                f", presets={held_presets}" if held_presets else ""
            )
            print(
                f"[WARN] Another session is building ({detail}); waiting for build slot...",
                file=sys.stderr,
                flush=True,
            )

        lock_ctx = (
            contextlib.nullcontext()
            if args.no_lock
            else acquire_build_lock(
                timeout=args.lock_timeout,
                metadata={"presets": selected_presets, "jobs": args.jobs},
                on_wait=notify_lock_wait,
            )
        )
        try:
            with lock_ctx:
                for preset in selected_presets:
                    if not compact:
                        print(f"\n== {preset} ==", flush=True)
                    build = [
                        "cmake",
                        "--build",
                        "--preset",
                        preset,
                        "--parallel",
                        str(args.jobs),
                    ]
                    if args.target:
                        build += ["--target", *args.target]
                    if args.reconfigure or needs_configure(preset, ROOT):
                        if not runner.run(
                            f"{preset}/configure", ["cmake", "--preset", preset]
                        ):
                            continue
                    if not runner.run(f"{preset}/build", build) or args.build_only:
                        continue
                    if preset == "win-mingw-shipping" and not args.test_regex:
                        # This preset disables MOSAIC_BUILD_TESTS.
                        runner.run(
                            f"{preset}/binary",
                            python_command("check_binary.py", "ship"),
                        )
                        continue
                    ctest_cmd = [
                        "ctest",
                        "--preset",
                        preset,
                        "--no-tests=error",
                    ]
                    if args.test_regex:
                        ctest_cmd += ["-R", args.test_regex]
                    tests_passed = runner.run(f"{preset}/test", ctest_cmd)
                    if preset.endswith("-headless") and not args.test_regex:
                        suffix = ".exe" if sys.platform == "win32" else ""
                        binary = f"build/{preset}/bin/mosaic_headless{suffix}"
                        runner.run(
                            f"{preset}/binary",
                            python_command("check_binary.py", "headless", binary),
                        )
                    if args.smoke and tests_passed and PRESETS[preset].graphics:
                        runner.run(
                            f"{preset}/smoke",
                            python_command("smoke_run.py", "--preset", preset),
                        )
        except BuildLockTimeoutError as error:
            print(f"[FAIL] {error}", file=sys.stderr, flush=True)
            return 1

    log_dir = runner.logs.relative_to(ROOT).as_posix()
    report = f"{runner.total - runner.failed}/{runner.total} steps passed | {log_dir}"
    if runner.failed:
        print(f"[FAIL] {report}", file=sys.stderr, flush=True)
    else:
        print(f"[PASS] {report}", flush=True)
    return int(bool(runner.failed))


if __name__ == "__main__":
    sys.exit(main())
