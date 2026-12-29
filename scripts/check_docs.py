#!/usr/bin/env python3
"""Validate Mosaic documentation links, code-block headers, example excerpts, presets, and invariants.

A fenced block preceded by the line `<!-- excerpt: examples/<path> -->` must appear in that file as
one contiguous run of lines. Common indentation and trailing spaces are ignored.
"""

from __future__ import annotations

import json
import pathlib
import re
import sys
import textwrap

ROOT = pathlib.Path(__file__).resolve().parent.parent
REQUIRED_DOCS = (
    ROOT / "README.md",
    ROOT / "AGENTS.md",
    ROOT / "CONTRIBUTING.md",
    ROOT / "CHANGELOG.md",
    ROOT / ".github" / "SECURITY.md",
    ROOT / ".github" / "SUPPORT.md",
    ROOT / ".github" / "CODE_OF_CONDUCT.md",
    ROOT / ".github" / "PULL_REQUEST_TEMPLATE.md",
    ROOT / "editor" / "README.md",
    ROOT / "examples" / "README.md",
    ROOT / "tools" / "README.md",
    ROOT / "scripts" / "README.md",
    ROOT / "docs" / "README.md",
    ROOT / "docs" / "MANIFESTO.md",
    ROOT / "docs" / "ARCHITECTURE.md",
    ROOT / "docs" / "reference" / "ci-baselines.md",
)

LINK_RE = re.compile(r"\[[^\]]+\]\(([^)]+)\)")
FENCE_RE = re.compile(r"```([^\n`]*)\n(.*?)```", re.DOTALL)
INCLUDE_MOSAIC_RE = re.compile(r'#\s*include\s*<mosaic/([^>]+)>')
PRESET_RE = re.compile(r"`((?:win|linux)-(?:mingw|msvc|gcc\d+|clang|vulkan)-[a-z0-9-]+)`")
EXCERPT_RE = re.compile(r"^\s*<!--\s*excerpt:\s*(.*?)\s*-->\s*$")


def collect_docs(root: pathlib.Path) -> list[pathlib.Path]:
    docs: dict[pathlib.Path, None] = {}
    for req in REQUIRED_DOCS:
        rel = req.relative_to(ROOT)
        docs[root / rel] = None
    for folder in ("docs", "editor/docs", "templates"):
        for md in sorted((root / folder).rglob("*.md")):
            docs[md] = None
    return list(docs.keys())


def heading_anchors(text: str) -> set[str]:
    """The anchors GitHub gives the headings of a document."""
    anchors: set[str] = set()
    for title in re.findall(r"^#{1,6}\s+(.+?)\s*$", FENCE_RE.sub("", text), re.MULTILINE):
        title = re.sub(r"\[([^\]]+)\]\([^)]*\)", r"\1", title).lower()
        slug = base = re.sub(r"[^\w\- ]", "", title).replace(" ", "-")
        repeat = 0
        while slug in anchors:
            repeat += 1
            slug = f"{base}-{repeat}"
        anchors.add(slug)
    return anchors


def load_preset_names(presets_file: pathlib.Path) -> set[str]:
    if not presets_file.is_file():
        return set()
    data = json.loads(presets_file.read_text(encoding="utf-8"))
    return {entry["name"] for entry in data.get("configurePresets", [])}


def header_exists(include_root: pathlib.Path, header: str) -> bool:
    """True for a header in the tree or one CMake generates from `<header>.in`."""
    return (include_root / header).is_file() or (include_root / f"{header}.in").is_file()


def normalize_lines(lines: list[str]) -> list[str]:
    return textwrap.dedent("\n".join(line.rstrip() for line in lines)).split("\n")


def excerpt_error(root: pathlib.Path, source: str, block: list[str]) -> str | None:
    """Explain why `block` is not an excerpt of the example file `source`, or return None."""
    examples = (root / "examples").resolve()
    path = (root / source).resolve()
    if not path.is_relative_to(examples):
        return f"excerpt source must be under examples/: {source}"
    if not path.is_file():
        return f"excerpt source does not exist: {source}"
    wanted = normalize_lines(block)
    if not any(wanted):
        return f"empty excerpt of {source}"
    lines = path.read_text(encoding="utf-8").splitlines()
    best = 0
    for start in range(len(lines) - len(wanted) + 1):
        window = normalize_lines(lines[start : start + len(wanted)])
        if window == wanted:
            return None
        matched = 0
        while matched < len(wanted) and window[matched].strip() == wanted[matched].strip():
            matched += 1
        best = max(best, matched)
    culprit = wanted[min(best, len(wanted) - 1)].strip()
    return f"excerpt does not match {source} (block line {best + 1}: `{culprit}`)"


def check_excerpts(root: pathlib.Path, rel: str, text: str) -> list[str]:
    errors: list[str] = []
    pending: tuple[int, str] | None = None  # marker line number and source path
    block: list[str] | None = None
    in_fence = False
    for number, line in enumerate(text.splitlines(), 1):
        if line.lstrip().startswith("```"):
            if not in_fence:
                in_fence = True
                block = [] if pending else None
                continue
            in_fence = False
            if pending and block is not None:
                if reason := excerpt_error(root, pending[1], block):
                    errors.append(f"{rel}:{pending[0]}: {reason}")
                pending = block = None
            continue
        if in_fence:
            if block is not None:
                block.append(line)
            continue
        marker = EXCERPT_RE.match(line)
        if pending and (marker or line.strip()):
            errors.append(f"{rel}:{pending[0]}: excerpt marker is not followed by a code block")
            pending = None
        if marker:
            pending = (number, marker.group(1))
    if pending:
        errors.append(f"{rel}:{pending[0]}: excerpt marker is not followed by a closed code block")
    return errors


def check_docs(root: pathlib.Path = ROOT) -> tuple[list[str], int]:
    errors: list[str] = []
    docs = collect_docs(root)
    engine_presets = load_preset_names(root / "CMakePresets.json")
    editor_presets = load_preset_names(root / "editor" / "CMakePresets.json")
    include_root = root / "engine" / "include" / "mosaic"

    for doc in docs:
        if not doc.exists():
            errors.append(
                f"Missing required documentation file: {doc.relative_to(root)}"
            )
            continue
        text = doc.read_text(encoding="utf-8")
        rel = doc.relative_to(root).as_posix()

        if doc.name == "ARCHITECTURE.md":
            lines = text.splitlines()
            if len(lines) >= 400:
                errors.append(
                    f"ARCHITECTURE.md exceeds 400-line budget ({len(lines)} lines)"
                )

        if "C++26" in text:
            for i, line in enumerate(text.splitlines(), 1):
                if (
                    "C++26" in line
                    and "not" not in line.lower()
                    and "never" not in line.lower()
                ):
                    errors.append(f"{rel}:{i}: stale C++26 claim: {line.strip()}")

        text_no_fences = FENCE_RE.sub("", text)
        for m in LINK_RE.finditer(text_no_fences):
            target = m.group(1).strip()
            if not target or target.startswith(("http://", "https://", "mailto:")):
                continue
            path_part, _, anchor = target.partition("#")
            resolved = (doc.parent / path_part).resolve() if path_part else doc
            if not resolved.exists():
                errors.append(f"{rel}: broken link -> {target}")
            elif anchor and resolved.suffix == ".md":
                if anchor not in heading_anchors(resolved.read_text(encoding="utf-8")):
                    errors.append(f"{rel}: no such heading -> {target}")

        # Verify every #include <mosaic/...> inside fenced code blocks exists on disk.
        if include_root.is_dir():
            for fm in FENCE_RE.finditer(text):
                lang = fm.group(1).strip().lower()
                body = fm.group(2)
                if lang not in ("", "cpp", "c++", "cc", "cxx", "hpp", "h"):
                    continue
                for line in body.splitlines():
                    if "illustrative" in line.lower():
                        continue
                    for im in INCLUDE_MOSAIC_RE.finditer(line):
                        hdr_rel = im.group(1).strip()
                        if "*" in hdr_rel or "..." in hdr_rel:
                            continue
                        if not header_exists(include_root, hdr_rel):
                            errors.append(
                                f"{rel}: non-existent header in code block -> <mosaic/{hdr_rel}>"
                            )

        # Verify backtick-quoted CMake preset names exist in CMakePresets.json.
        # The editor has its own presets, and its docs name the engine's too.
        valid_presets = engine_presets | (editor_presets if rel.startswith("editor/") else set())
        if engine_presets:
            for pm in PRESET_RE.finditer(text):
                preset = pm.group(1)
                if preset not in valid_presets:
                    errors.append(f"{rel}: unknown CMake preset -> `{preset}`")

        errors.extend(check_excerpts(root, rel, text))

    return errors, len(docs)


def main() -> int:
    errors, count = check_docs(ROOT)
    if errors:
        for e in errors:
            print(f"ERROR: {e}", file=sys.stderr)
        return 1
    print(
        f"check_docs.py PASSED ({count} docs verified, ARCHITECTURE.md < 400 lines, "
        "0 broken links, 0 stale headers, matching example excerpts, valid presets)."
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
