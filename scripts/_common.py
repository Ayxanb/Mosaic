#!/usr/bin/env python3
"""Shared repository metadata, build locking, C++ tokenizing, and diagnostic parsers."""

from __future__ import annotations

import contextlib
import json
import os
import re
import subprocess
import sys
import time
from dataclasses import dataclass, field
from pathlib import Path
from typing import Callable, Iterator, Sequence

# Prevent Python bytecode (__pycache__ / *.pyc) across all scripts and subprocesses.
sys.dont_write_bytecode = True
os.environ.setdefault("PYTHONDONTWRITEBYTECODE", "1")

ROOT = Path(__file__).resolve().parent.parent

# Sample executable -> the directory it owns under bin/content/. All also use content/engine.
SAMPLE_CONTENT: dict[str, str | None] = {
    "mosaic_vulkan_sandbox": "sandbox",
    "mosaic_hello_2d": "hello_2d",
    "mosaic_hello_3d": None,  # uses only the engine pack
    "mosaic_fps_sample": "fps_sample",
    "mosaic_tps_sample": "tps_sample",
}
SAMPLE_BINARIES: tuple[str, ...] = tuple(SAMPLE_CONTENT)


@dataclass(frozen=True)
class PresetInfo:
    name: str
    profile: str
    linkage: str
    graphics: bool
    summary: str
    app_binary: str

    @property
    def has_tests(self) -> bool:
        """Shipping presets turn MOSAIC_BUILD_TESTS off."""
        return self.profile != "Release"


PRESETS: dict[str, PresetInfo] = {
    "win-mingw-debug": PresetInfo(
        "win-mingw-debug",
        "Debug",
        "STATIC",
        True,
        "Windows LLVM-MinGW UCRT Debug (DWARF, Static)",
        "mosaic_vulkan_sandbox.exe",
    ),
    "win-mingw-profile": PresetInfo(
        "win-mingw-profile",
        "RelWithDebInfo",
        "STATIC",
        True,
        "Windows LLVM-MinGW UCRT Profile (CodeView + PDB)",
        "mosaic_vulkan_sandbox.exe",
    ),
    "win-mingw-shipping": PresetInfo(
        "win-mingw-shipping",
        "Release",
        "STATIC",
        True,
        "Windows LLVM-MinGW UCRT Shipping (Static ThinLTO)",
        "mosaic_vulkan_sandbox.exe",
    ),
    "win-mingw-shared-debug": PresetInfo(
        "win-mingw-shared-debug",
        "Debug",
        "SHARED",
        True,
        "Windows LLVM-MinGW UCRT Debug (engine DLLs)",
        "mosaic_vulkan_sandbox.exe",
    ),
    "win-mingw-shared-profile": PresetInfo(
        "win-mingw-shared-profile",
        "RelWithDebInfo",
        "SHARED",
        True,
        "Windows LLVM-MinGW UCRT Profile (engine DLLs)",
        "mosaic_vulkan_sandbox.exe",
    ),
    "win-mingw-null-debug": PresetInfo(
        "win-mingw-null-debug",
        "Debug",
        "STATIC",
        False,
        "Windows LLVM-MinGW UCRT Debug (Null RHI with graphics modules)",
        "mosaic_tests.exe",
    ),
    "win-mingw-headless": PresetInfo(
        "win-mingw-headless",
        "Debug",
        "STATIC",
        False,
        "Windows LLVM-MinGW UCRT Headless (Null RHI)",
        "mosaic_tests.exe",
    ),
    "linux-gcc14-debug": PresetInfo(
        "linux-gcc14-debug",
        "Debug",
        "STATIC",
        False,
        "Linux GCC 14 Debug (Null RHI + -fno-exceptions -fno-rtti)",
        "mosaic_tests",
    ),
    "linux-gcc14-headless": PresetInfo(
        "linux-gcc14-headless",
        "Debug",
        "STATIC",
        False,
        "Linux GCC 14 Headless (no graphics modules, SDL3, or X11/Wayland)",
        "mosaic_tests",
    ),
    "linux-gcc14-modules-off": PresetInfo(
        "linux-gcc14-modules-off",
        "Debug",
        "STATIC",
        False,
        "Linux GCC 14 Debug without the audio, AI, input, stats and scene modules (Null RHI)",
        "mosaic_tests",
    ),
    "linux-gcc14-shared-debug": PresetInfo(
        "linux-gcc14-shared-debug",
        "Debug",
        "SHARED",
        False,
        "Linux GCC 14 Debug (Null RHI, engine shared objects)",
        "mosaic_tests",
    ),
    "linux-vulkan-debug": PresetInfo(
        "linux-vulkan-debug",
        "Debug",
        "STATIC",
        True,
        "Linux GCC 14 Debug (Vulkan RHI + -fno-exceptions -fno-rtti)",
        "mosaic_vulkan_sandbox",
    ),
    "linux-vulkan-shared-debug": PresetInfo(
        "linux-vulkan-shared-debug",
        "Debug",
        "SHARED",
        True,
        "Linux GCC 14 Debug (Vulkan RHI, engine shared objects)",
        "mosaic_vulkan_sandbox",
    ),
    "linux-vulkan-shipping": PresetInfo(
        "linux-vulkan-shipping",
        "Release",
        "STATIC",
        True,
        "Linux GCC 14 Shipping (Vulkan RHI, Static Release)",
        "mosaic_vulkan_sandbox",
    ),
    "linux-clang-asan-ubsan": PresetInfo(
        "linux-clang-asan-ubsan",
        "RelWithDebInfo",
        "STATIC",
        False,
        "Linux Clang ASan+LSan+UBSan",
        "mosaic_tests",
    ),
    "linux-clang-tsan": PresetInfo(
        "linux-clang-tsan",
        "RelWithDebInfo",
        "STATIC",
        False,
        "Linux Clang TSan (Isolated)",
        "mosaic_tests",
    ),
    "win-msvc-debug": PresetInfo(
        "win-msvc-debug",
        "Debug",
        "STATIC",
        True,
        "Windows MSVC 19.40+ Secondary CI Lane",
        "mosaic_vulkan_sandbox.exe",
    ),
}

ALL_PRESET_NAMES: tuple[str, ...] = tuple(PRESETS.keys())


# Literals are matched so that comment markers inside them are not mistaken for comments.
CPP_TOKEN_RE = re.compile(
    r'''
      R"(?P<delim>[^()\\\s]{0,16})\(.*?\)(?P=delim)"  # raw string
    | "(?:\\.|[^"\\\n])*"                             # string
    | (?<!\w)\.?\d(?:'?[\w.])*                         # number with digit separators
    | '(?:\\.|[^'\\\n])+'                             # character
    | (?P<comment>/\*.*?\*/|//[^\n]*)
    ''',
    re.DOTALL | re.VERBOSE,
)


def cpp_comments(text: str) -> Iterator[tuple[int, str]]:
    """Yield (1-based line, text) for every comment in C++ or Slang source."""
    for match in CPP_TOKEN_RE.finditer(text):
        if match["comment"]:
            yield text.count("\n", 0, match.start()) + 1, match["comment"]


def blank_cpp_comments(text: str, *, literals: bool = False) -> str:
    """Replace comments (and optionally string/char literals) with spaces, keeping line numbers."""

    def blank(match: re.Match[str]) -> str:
        token = match[0]
        if match["comment"] or (literals and token[0] in "R\"'"):
            return re.sub(r"[^\n]", " ", token)
        return token

    return CPP_TOKEN_RE.sub(blank, text)


def default_preset() -> str:
    """Return the default CMake configure preset for the current host platform."""
    return "win-mingw-debug" if sys.platform == "win32" else "linux-gcc14-debug"


@dataclass
class CmdResult:
    cmd: list[str]
    returncode: int
    stdout: str
    stderr: str
    duration: float

    @property
    def ok(self) -> bool:
        return self.returncode == 0

    @property
    def combined_output(self) -> str:
        if self.stdout and self.stderr:
            return self.stdout.rstrip("\n") + "\n" + self.stderr
        return self.stdout or self.stderr


@dataclass
class DiagnosticSummary:
    errors: list[str] = field(default_factory=list)
    warnings: list[str] = field(default_factory=list)
    raw_tail: list[str] = field(default_factory=list)


DIAG_ERROR_RE = re.compile(
    r"^(?:.+?:\d+(?::\d+)?:\s*(?:fatal )?error:|CMake Error|FAILED:|ninja: error:|ld\.lld(?:\.exe)?: error:|lld-link: error:)",
    re.IGNORECASE,
)
DIAG_WARN_RE = re.compile(r"^.+?:\d+(?::\d+)?:\s*warning:", re.IGNORECASE)
NINJA_PROGRESS_RE = re.compile(r"^\[\d+/\d+\]\s+")


def default_jobs() -> int:
    """Return a gentle parallel build job count leaving headroom for parallel sessions and the OS."""
    env_jobs = os.environ.get("MOSAIC_JOBS") or os.environ.get(
        "CMAKE_BUILD_PARALLEL_LEVEL"
    )
    if env_jobs and env_jobs.isdigit() and int(env_jobs) > 0:
        return int(env_jobs)
    cpu = os.cpu_count() or 4
    return max(2, min(cpu // 2, 6))


def common_repo_root(root: Path = ROOT) -> Path:
    """Resolve the primary repository root even when invoked from a linked git checkout."""
    dot_git = root / ".git"
    if dot_git.is_file():
        try:
            first_line = (
                dot_git.read_text(encoding="utf-8", errors="replace")
                .splitlines()[0]
                .strip()
            )
            if first_line.lower().startswith("gitdir:"):
                git_dir = Path(first_line.split(":", 1)[1].strip())
                if not git_dir.is_absolute():
                    git_dir = (root / git_dir).resolve()
                commondir_file = git_dir / "commondir"
                if commondir_file.is_file():
                    rel_common = commondir_file.read_text(
                        encoding="utf-8", errors="replace"
                    ).strip()
                    common_git = (git_dir / rel_common).resolve()
                    if common_git.name == ".git":
                        return common_git.parent
                elif (
                    git_dir.parent.name == "worktrees"
                    and git_dir.parent.parent.name == ".git"
                ):
                    return git_dir.parent.parent.parent
        except OSError:
            pass
    return root


class BuildLockTimeoutError(TimeoutError):
    """Raised when waiting for an active repository build lock exceeds the timeout."""


def _try_lock_byte0(fd: int) -> bool:
    if os.name == "nt":
        import msvcrt

        os.lseek(fd, 0, os.SEEK_SET)
        try:
            msvcrt.locking(fd, msvcrt.LK_NBLCK, 1)
            return True
        except OSError:
            return False
    else:
        import fcntl

        try:
            fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
            return True
        except OSError:
            return False


def _unlock_byte0(fd: int) -> None:
    if os.name == "nt":
        import msvcrt

        os.lseek(fd, 0, os.SEEK_SET)
        try:
            msvcrt.locking(fd, msvcrt.LK_UNLCK, 1)
        except OSError:
            pass
    else:
        import fcntl

        try:
            fcntl.flock(fd, fcntl.LOCK_UN)
        except OSError:
            pass


def read_build_lock_holder(lock_path: Path) -> dict[str, object]:
    """Read unlocked owner metadata starting at byte offset 1, if available."""
    try:
        raw_fd = os.open(str(lock_path), os.O_RDONLY)
    except OSError:
        return {}
    try:
        os.lseek(raw_fd, 1, os.SEEK_SET)
        payload = (
            os.read(raw_fd, 4096).decode("utf-8", errors="replace").strip("\x00 \r\n")
        )
        if payload:
            data = json.loads(payload)
            if isinstance(data, dict):
                return data
    except (OSError, ValueError):
        pass
    finally:
        os.close(raw_fd)
    return {}


@contextlib.contextmanager
def acquire_build_lock(
    lock_path: Path | None = None,
    *,
    timeout: float = 900.0,
    poll_interval: float = 0.5,
    metadata: dict[str, object] | None = None,
    on_wait: Callable[[dict[str, object]], None] | None = None,
) -> Iterator[Path]:
    """Serialize heavy CMake/Ninja/CTest invocations across sessions using an OS kernel file lock.

    Byte 0 holds the kernel lock (auto-released by the OS if the process crashes or is terminated);
    bytes 1.. hold JSON metadata so waiting sessions can inspect who owns the lock on Windows.
    """
    resolved_lock = lock_path or (
        common_repo_root(ROOT) / "build" / ".verify-build.lock"
    )
    resolved_lock.parent.mkdir(parents=True, exist_ok=True)
    flags = os.O_CREAT | os.O_RDWR
    if hasattr(os, "O_BINARY"):
        flags |= os.O_BINARY
    fd = os.open(str(resolved_lock), flags, 0o666)
    acquired = False
    notified = False
    deadline = time.monotonic() + max(0.0, timeout)

    try:
        try:
            if os.fstat(fd).st_size == 0:
                os.write(fd, b"\n")
        except OSError:
            pass

        while True:
            if _try_lock_byte0(fd):
                acquired = True
                break
            holder = read_build_lock_holder(resolved_lock)
            if not notified and on_wait is not None:
                on_wait(holder)
                notified = True
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                holder_desc = f" (held by {holder})" if holder else ""
                raise BuildLockTimeoutError(
                    f"Timed out after {format_duration(timeout)} waiting for build lock "
                    f"{resolved_lock.as_posix()}{holder_desc}"
                )
            time.sleep(min(poll_interval, remaining))

        info: dict[str, object] = {
            "pid": os.getpid(),
            "cwd": ROOT.as_posix(),
            "started": round(time.time(), 1),
        }
        if metadata:
            info.update(metadata)
        encoded = (json.dumps(info, ensure_ascii=True) + "\n").encode("utf-8")
        try:
            os.lseek(fd, 1, os.SEEK_SET)
            os.write(fd, encoded)
            os.ftruncate(fd, 1 + len(encoded))
        except OSError:
            pass

        yield resolved_lock
    finally:
        if acquired:
            try:
                os.lseek(fd, 1, os.SEEK_SET)
                os.ftruncate(fd, 1)
            except OSError:
                pass
            _unlock_byte0(fd)
        os.close(fd)


def write_text_lf(path: Path, content: str) -> bool:
    """Write UTF-8 text with LF line endings only if content changed. Returns True if written."""
    normalized = content.replace("\r\n", "\n")
    if path.is_file():
        existing = path.read_bytes()
        if existing == normalized.encode("utf-8"):
            return False
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("w", encoding="utf-8", newline="\n") as handle:
        handle.write(normalized)
    return True


def run_cmd(
    cmd: Sequence[str | Path],
    *,
    cwd: Path = ROOT,
    env: dict[str, str] | None = None,
    capture: bool = True,
    timeout: float | None = None,
) -> CmdResult:
    """Execute a subprocess with UTF-8 decoding, PYTHONDONTWRITEBYTECODE=1, and timing."""
    str_cmd = [str(part) for part in cmd]
    merged_env = os.environ.copy()
    merged_env["PYTHONDONTWRITEBYTECODE"] = "1"
    if env:
        merged_env.update(env)

    start = time.perf_counter()
    try:
        if capture:
            proc = subprocess.run(
                str_cmd,
                cwd=cwd,
                env=merged_env,
                capture_output=True,
                text=True,
                encoding="utf-8",
                errors="replace",
                timeout=timeout,
            )
            return CmdResult(
                cmd=str_cmd,
                returncode=proc.returncode,
                stdout=proc.stdout,
                stderr=proc.stderr,
                duration=time.perf_counter() - start,
            )
        proc = subprocess.run(
            str_cmd,
            cwd=cwd,
            env=merged_env,
            timeout=timeout,
        )
        return CmdResult(
            cmd=str_cmd,
            returncode=proc.returncode,
            stdout="",
            stderr="",
            duration=time.perf_counter() - start,
        )
    except subprocess.TimeoutExpired as exc:
        out = (
            exc.stdout.decode("utf-8", errors="replace")
            if isinstance(exc.stdout, bytes)
            else (exc.stdout or "")
        )
        err = (
            exc.stderr.decode("utf-8", errors="replace")
            if isinstance(exc.stderr, bytes)
            else (exc.stderr or "")
        )
        return CmdResult(
            cmd=str_cmd,
            returncode=124,
            stdout=out,
            stderr=err + f"\nCommand timed out after {timeout}s",
            duration=time.perf_counter() - start,
        )
    except FileNotFoundError as exc:
        return CmdResult(
            cmd=str_cmd,
            returncode=127,
            stdout="",
            stderr=f"Executable not found: {str_cmd[0]} ({exc})",
            duration=time.perf_counter() - start,
        )


def parse_diagnostics(
    output: str, *, max_errors: int = 25, max_warnings: int = 10
) -> DiagnosticSummary:
    """Extract deduplicated compiler/linker/CMake errors and warnings for low-noise reporting."""
    summary = DiagnosticSummary()
    seen_errors: set[str] = set()
    seen_warnings: set[str] = set()
    non_progress_lines: list[str] = []

    for raw_line in output.splitlines():
        line = raw_line.rstrip()
        if not line or NINJA_PROGRESS_RE.match(line):
            continue
        non_progress_lines.append(line)
        if DIAG_ERROR_RE.match(line):
            if line not in seen_errors and len(summary.errors) < max_errors:
                seen_errors.add(line)
                summary.errors.append(line)
        elif DIAG_WARN_RE.match(line):
            if line not in seen_warnings and len(summary.warnings) < max_warnings:
                seen_warnings.add(line)
                summary.warnings.append(line)

    summary.raw_tail = non_progress_lines[-20:]
    return summary


def preset_build_dir(preset: str, root: Path = ROOT) -> Path:
    return root / "build" / preset


def is_preset_configured(preset: str, root: Path = ROOT) -> bool:
    build_dir = preset_build_dir(preset, root)
    return (build_dir / "build.ninja").is_file() and (
        build_dir / "CMakeCache.txt"
    ).is_file()


def needs_configure(preset: str, root: Path = ROOT) -> bool:
    """Return True when CMake preset configuration must run before invoking Ninja.

    Once `build.ninja` and `CMakeCache.txt` exist, Ninja's built-in RERUN_CMAKE rule
    automatically reconfigures when `CMakeLists.txt` or `cmake/*.cmake` change. We only
    force `cmake --preset` when unconfigured or when preset JSON files are newer than `build.ninja`.
    """
    if not is_preset_configured(preset, root):
        return True
    ninja_mtime = (preset_build_dir(preset, root) / "build.ninja").stat().st_mtime
    for name in ("CMakePresets.json", "CMakeUserPresets.json"):
        candidate = root / name
        if candidate.is_file() and candidate.stat().st_mtime > ninja_mtime:
            return True
    return False


def format_duration(seconds: float) -> str:
    if seconds < 1.0:
        return f"{seconds * 1000:.0f}ms"
    if seconds < 60.0:
        return f"{seconds:.2f}s"
    mins = int(seconds // 60)
    rem = seconds - mins * 60
    return f"{mins}m {rem:.1f}s"
