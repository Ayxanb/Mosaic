#!/usr/bin/env python3
"""Check that every doctest case in a test executable belongs to exactly one CTest group."""

import argparse
import re
import subprocess
import sys

sys.dont_write_bytecode = True

COUNT_RE = re.compile(r"test cases passing the current filters:\s*(\d+)")


def count_cases(executable: str, *filters: str) -> int:
    """Number of test cases, skipped ones included, that the doctest filters select."""
    result = subprocess.run(
        [executable, "--no-intro", "--no-version", "--no-skip", "--count", *filters],
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
    )
    match = COUNT_RE.search(result.stdout)
    if result.returncode or not match:
        raise RuntimeError(
            f"{executable} exited {result.returncode} without a test count: "
            f"{(result.stdout + result.stderr).strip()[-500:]}"
        )
    return int(match[1])


def coverage_errors(executable: str, groups: dict[str, str]) -> list[str]:
    """Compare the groups' --source-file filters with the whole suite."""
    total = count_cases(executable)
    counts = {name: count_cases(executable, f"--source-file={pattern}") for name, pattern in groups.items()}
    errors = []
    uncovered = count_cases(executable, f"--source-file-exclude={','.join(groups.values())}")
    if uncovered:
        errors.append(f"{uncovered} test case(s) belong to no group")
    # With nothing uncovered, a surplus can only come from cases selected twice.
    covered = total - uncovered
    if sum(counts.values()) != covered:
        errors.append(
            f"groups select {sum(counts.values())} test cases but cover {covered}: "
            + ", ".join(f"{name}={count}" for name, count in counts.items())
        )
    return errors


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable")
    parser.add_argument(
        "--group", action="append", required=True, metavar="NAME=PATTERNS",
        help="group name and its comma-separated --source-file patterns",
    )
    args = parser.parse_args(argv)
    groups = dict(entry.split("=", 1) for entry in args.group)

    try:
        errors = coverage_errors(args.executable, groups)
    except (OSError, RuntimeError) as error:
        errors = [str(error)]
    for error in errors:
        print(f"[coverage][ERROR] {error}", file=sys.stderr)
    if not errors:
        print(f"[coverage] every test case is in exactly one of {len(groups)} groups")
    return int(bool(errors))


if __name__ == "__main__":
    sys.exit(main())
