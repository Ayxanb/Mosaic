#!/usr/bin/env python3
"""Reject comments that record how code was written instead of what it does.

Banned in first-party C++ and Slang comments: AI/assistant names, session, workstream and
work-package tags, TODO/FIXME/XXX markers without an issue reference such as TODO(#123),
and decorative ASCII banner dividers. Non-ASCII typography (dashes, curly quotes, ellipsis,
bullet, minus sign, arrows, emojis) and mojibake (UTF-8 decoded as Windows-1252 or Latin-1)
are banned anywhere in the source.
"""

from __future__ import annotations

import re
import sys

sys.dont_write_bytecode = True

from _common import ROOT, cpp_comments

SCAN_DIRS = (
    "editor/samples",
    "editor/src",
    "editor/tests",
    "engine/include",
    "engine/src",
    "engine/assets/shaders_slang",
    "examples",
    "templates",
    "tests",
    "tools",
)
EXTENSIONS = {".hpp", ".h", ".cpp", ".inl", ".slang"}

BANNED = (
    (
        "AI/assistant name",
        re.compile(
            r"\b(?:claude|anthropic|chatgpt|gpt-?\d\w*|openai|copilot|gemini|codex|llm"
            r"|ai[- ](?:generated|assisted|assistant))\b",
            re.IGNORECASE,
        ),
    ),
    (
        "session/workstream tag",
        re.compile(
            r"\b(?:workstream|work package|wp-?\d[\d.]*|(?:wave|sprint) \d+)\b",
            re.IGNORECASE,
        ),
    ),
    ("untracked marker", re.compile(r"\b(?:TODO|FIXME|XXX)\b(?!\(#\d+\))")),
    ("decorative banner divider", re.compile(r"[-=*#~]{12,}")),
)

UNICODE_TYPOGRAPHY = re.compile(
    r"[\u2013-\u2015\u2018\u2019\u201C\u201D\u2022\u2026\u2190\u2192\u2194\u2212"
    r"\U0001F300-\U0001FAFF\u2600-\u27BF]"
)

# A UTF-8 lead byte read as a character (U+00C2, U+00C3, U+00E2, U+00F0), followed by a
# continuation byte read as Latin-1 (U+0080-U+00BF) or as Windows-1252 (the rest of the class).
# Accented letters in real words are followed by none of these.
MOJIBAKE = re.compile(
    r"[\u00C2\u00C3\u00E2\u00F0]"
    r"[\u0080-\u00BF\u0152\u0153\u0160\u0161\u0178\u017D\u017E\u0192\u02C6\u02DC"
    r"\u2013\u2014\u2018-\u201E\u2020-\u2022\u2026\u2030\u2039\u203A\u20AC\u2122]+"
)

LINE_RULES = (("mojibake", MOJIBAKE), ("non-ASCII typography", UNICODE_TYPOGRAPHY))


def find_banned_comments(text: str) -> list[tuple[int, str, str]]:
    """Return (line, rule, matched text) for each banned marker found in a comment."""
    found = []
    for line, comment in cpp_comments(text):
        for rule, pattern in BANNED:
            for match in pattern.finditer(comment):
                offset = comment.count("\n", 0, match.start())
                found.append((line + offset, rule, match[0]))
    # split("\n"), not splitlines(): mojibake can contain U+0085, which splitlines() breaks on.
    for line_no, line in enumerate(text.split("\n"), 1):
        for rule, pattern in LINE_RULES:
            for match in pattern.finditer(line):
                found.append((line_no, rule, match[0]))
    return found


def main() -> int:
    errors: list[str] = []
    scanned = 0
    for folder in SCAN_DIRS:
        for path in sorted((ROOT / folder).rglob("*")):
            if not path.is_file() or path.suffix not in EXTENSIONS:
                continue
            scanned += 1
            rel = path.relative_to(ROOT).as_posix()
            for line, rule, marker in find_banned_comments(
                path.read_text(encoding="utf-8", errors="replace")
            ):
                errors.append(f"{rel}:{line}: {rule}: {marker!a}")
    for error in errors:
        print(f"COMMENT ERROR: {error}", file=sys.stderr)
    if not errors:
        print(f"check_comments.py PASSED ({scanned} files, 0 banned markers).")
    return int(bool(errors))


if __name__ == "__main__":
    raise SystemExit(main())
