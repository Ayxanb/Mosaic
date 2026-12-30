#!/usr/bin/env python3
"""Check first-party C++ sources for duplicate includes, reimplemented hashes, unsafe fopen paths, throws, and const_cast."""

from pathlib import Path
import re
import sys

sys.dont_write_bytecode = True

from _common import ROOT, blank_cpp_comments

CODE_DIRS = (
    "editor/samples",
    "editor/src",
    "editor/tests",
    "engine/include/mosaic",
    "engine/src",
    "examples",
    "templates",
    "tests",
    "tools",
)
EXTENSIONS = {".hpp", ".h", ".inl", ".cpp", ".c", ".cc"}

INCLUDE_RE = re.compile(r'^\s*#\s*include\s+([<"][^>"]+[>"])')
IF_DIR_RE = re.compile(r"^\s*#\s*(?:if|ifdef|ifndef)\b")
ENDIF_DIR_RE = re.compile(r"^\s*#\s*endif\b")

HASH_MAGIC_RE = re.compile(
    r"\b(?:0x[cC][bB][fF]29[cC][eE]484222325|14695981039346656037"
    r"|0x9[eE]3779[bB]97[fF]4[aA]7[cC]15|0x[bB][fF]58476[dD]1[cC][eE]4[eE]5[bB]9)[uUlL]*\b"
)
UNSAFE_FOPEN_RE = re.compile(r"\bfopen\s*\([^;\n]*\.string\(\)\.c_str\(\)")
THROW_RE = re.compile(r"\bthrow\s+")
CONST_CAST_RE = re.compile(r"\bconst_cast\s*<")

HASH_ALLOWED_FILES = {
    "engine/include/mosaic/base/hash.hpp",
}


def scan_file(path: Path, rel: str) -> list[str]:
    """Scan a single C/C++ file and return a list of hygiene violation strings."""
    errors: list[str] = []
    text = path.read_text(encoding="utf-8", errors="replace")
    seen_includes: dict[str, int] = {}
    if_depth = 0
    code_lines = blank_cpp_comments(text, literals=True).split("\n")

    for lineno, (raw_line, code) in enumerate(zip(text.split("\n"), code_lines), 1):
        # Track preprocessor depth for top-level duplicate include detection.
        if IF_DIR_RE.match(raw_line):
            if_depth += 1
        elif ENDIF_DIR_RE.match(raw_line):
            if_depth = max(0, if_depth - 1)
        elif if_depth == 0 and code.lstrip().startswith("#"):  # not text in a raw string
            inc_m = INCLUDE_RE.match(raw_line)
            if inc_m:
                inc_target = inc_m.group(1)
                if inc_target in seen_includes:
                    errors.append(
                        f"{rel}:{lineno}: duplicate #include {inc_target} "
                        f"(first at line {seen_includes[inc_target]})"
                    )
                else:
                    seen_includes[inc_target] = lineno

        if "code-hygiene: allow" in raw_line:
            continue
        if not code.strip():
            continue

        if rel not in HASH_ALLOWED_FILES and HASH_MAGIC_RE.search(code):
            errors.append(
                f"{rel}:{lineno}: inline FNV-1a/SplitMix64 constant (use mosaic/base/hash.hpp)"
            )
        if UNSAFE_FOPEN_RE.search(code):
            errors.append(
                f"{rel}:{lineno}: std::fopen with .string().c_str() (use platform::fs or path streams)"
            )
        if rel.startswith("engine/src/") and THROW_RE.search(code):
            errors.append(
                f"{rel}:{lineno}: raw 'throw' in engine/src/ (use Result<T> / VoidResult)"
            )
        if CONST_CAST_RE.search(code):
            errors.append(
                f"{rel}:{lineno}: const_cast (preserve const-correctness)"
            )

    return errors


def check_repo(root: Path = ROOT) -> list[str]:
    """Scan all first-party C++ under root and return violations."""
    errors: list[str] = []
    for folder in CODE_DIRS:
        base = root / folder
        if not base.is_dir():
            continue
        for path in sorted(base.rglob("*")):
            if not path.is_file() or path.suffix not in EXTENSIONS:
                continue
            rel = path.relative_to(root).as_posix()
            errors.extend(scan_file(path, rel))
    return errors


def main() -> int:
    errors = check_repo(ROOT)
    for err in errors:
        print(f"[code-hygiene][ERROR] {err}")
    if not errors:
        print("[code-hygiene] All first-party C++ clean.")
    else:
        print(f"[code-hygiene] {len(errors)} violation(s) found.")
    return int(bool(errors))


if __name__ == "__main__":
    sys.exit(main())
