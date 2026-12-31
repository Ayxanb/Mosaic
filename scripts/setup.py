#!/usr/bin/env python3
"""Set up Mosaic: check or install the tools, then build the SDK and the editor, or fetch a release.

  python scripts/setup.py                    build the SDK into sdk/ and the editor against it
  python scripts/setup.py --release          download the latest published SDK instead (no editor)
  python scripts/setup.py --preset <name>    build one engine preset instead
  python scripts/setup.py --check            say what is missing and change nothing

Tools that are missing go into a directory of the user, without administrator rights: on Windows all
of them, on Linux the Vulkan headers. The other Linux packages come from apt. Everything can be run
again; finished steps are skipped. install.ps1 and install.sh start this script on a new computer.
"""

from __future__ import annotations

import argparse
import dataclasses
import hashlib
import json
import os
import platform
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import time
import urllib.error
import urllib.request
import zipfile
from pathlib import Path

sys.dont_write_bytecode = True

from _common import PRESETS, ROOT, BuildLockTimeoutError, acquire_build_lock, default_jobs
import package_sdk

WINDOWS = sys.platform == "win32"
REPOSITORY = "Ayxanb/Mosaic"
SDK_PRESET = "win-mingw-shared-debug" if WINDOWS else "linux-vulkan-shared-debug"
EDITOR_PRESET = "win-mingw-debug" if WINDOWS else "linux-gcc14-debug"
EXE = ".exe" if WINDOWS else ""

# The oldest headers with VK_KHR_swapchain_maintenance1; see cmake/deps/Vulkan.cmake.
VULKAN_MINIMUM = (1, 4, 321)
CMAKE_MINIMUM = (3, 25)
CLANG_MINIMUM = (17,)
# What a full build of the SDK and the editor takes, with some room.
BUILD_GIB = 12
# Compiling the largest files takes about this much memory each.
GIB_PER_JOB = 1.5

APT_PACKAGES = (
    "git cmake ninja-build gcc-14 g++-14 pkg-config zlib1g-dev libvulkan-dev mesa-vulkan-drivers "
    "libdbus-1-dev "
    "libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxi-dev libxfixes-dev libxss-dev "
    "libxtst-dev libwayland-dev libxkbcommon-dev libdrm-dev libgbm-dev"
).split()


class SetupError(Exception):
    pass


@dataclasses.dataclass(frozen=True)
class Download:
    """An archive that is unpacked into <home>/tools/<name>."""

    name: str
    url: str
    sha256: str
    bin: str = "."


# LLVM-MinGW has the version of .github/workflows/release.yml, so that published SDKs link with it.
LLVM_MINGW = Download(
    "llvm-mingw-20250402",
    "https://github.com/mstorsjo/llvm-mingw/releases/download/20250402/"
    "llvm-mingw-20250402-ucrt-x86_64.zip",
    "4edc13d878b4ec49c2f1a6e9161abb093bbaefc8b7d129f3b3f57a22a4a41d38",
    "bin",
)
CMAKE = Download(
    "cmake-4.3.2",
    "https://github.com/Kitware/CMake/releases/download/v4.3.2/cmake-4.3.2-windows-x86_64.zip",
    "83d20c23f5c5f64b3b328785e35b23c532e33057a97ed6294acaca3781b78a01",
    "bin",
)
NINJA = Download(
    "ninja-1.13.2",
    "https://github.com/ninja-build/ninja/releases/download/v1.13.2/ninja-win.zip",
    "07fc8261b42b20e71d1720b39068c2e14ffcee6396b76fb7a795fb460b78dc65",
)
VULKAN_HEADERS = Download(
    "vulkan-headers-1.4.341",
    "https://github.com/KhronosGroup/Vulkan-Headers/archive/refs/tags/v1.4.341.tar.gz",
    "8876aad926b2e72bdefddc34885472d5332e2d20aa3ed57313466f0bc982cf3f",
)
# The version and checksums of cmake/deps/Slang.cmake. The engine build would fetch its own copy, but
# mosaic-cook needs one on PATH to compile the shaders of a game or in the editor.
SLANG_VERSION = "2026.21"
SLANG = Download(
    f"slang-{SLANG_VERSION}",
    f"https://github.com/shader-slang/slang/releases/download/v{SLANG_VERSION}/slang-{SLANG_VERSION}-"
    + ("windows-x86_64.zip" if WINDOWS else "linux-x86_64-glibc-2.27.tar.gz"),
    "4b6f509e73397175ed36a341beb7ad15f4fff5feaf5f6d95fecf896c0d86b8de"
    if WINDOWS
    else "1b75315dabc97bab349449502c2e64faaa849360c17d9fdf709c0628ad5365ac",
    "bin",
)


def home() -> Path:
    """Where tools and published SDKs are kept. install.ps1 uses the same directory."""
    if chosen := os.environ.get("MOSAIC_HOME"):
        return Path(chosen)
    if WINDOWS:
        return Path(os.environ["LOCALAPPDATA"]) / "Mosaic"
    return Path(os.environ.get("XDG_DATA_HOME") or Path.home() / ".local/share") / "mosaic"


def say(text: str = "") -> None:
    print(text, flush=True)


def version_of(text: str) -> tuple[int, ...]:
    """The first dotted number in a text, or an empty tuple."""
    found = re.search(r"\d+(?:\.\d+)+", text)
    return tuple(int(part) for part in found.group().split(".")) if found else ()


def dotted(version: tuple[int, ...]) -> str:
    return ".".join(map(str, version))


# Downloads


def request_for(url: str) -> urllib.request.Request:
    """GitHub allows few anonymous API requests per address, and CI machines share addresses."""
    request = urllib.request.Request(url, headers={"User-Agent": "mosaic-setup"})
    token = os.environ.get("GITHUB_TOKEN")
    if token and url.startswith("https://api.github.com/"):
        # Not sent on to another host by a redirect.
        request.add_unredirected_header("Authorization", f"Bearer {token}")
    return request


def fetch(url: str, target: Path, sha256: str | None = None, attempts: int = 4) -> None:
    """Download to target, which appears only when it is complete and has the checksum."""
    part = target.with_name(target.name + ".part")
    target.parent.mkdir(parents=True, exist_ok=True)
    for attempt in range(1, attempts + 1):
        try:
            with urllib.request.urlopen(request_for(url), timeout=60) as source, part.open("wb") as output:
                total = int(source.headers.get("Content-Length") or 0)
                digest, done, shown = hashlib.sha256(), 0, time.monotonic()
                while block := source.read(1 << 18):
                    output.write(block)
                    digest.update(block)
                    done += len(block)
                    if total and time.monotonic() - shown > 5:
                        shown = time.monotonic()
                        say(f"  {done * 100 // total}% of {total >> 20} MiB")
            if total and done != total:
                raise OSError(f"the download ended after {done} of {total} bytes")
            if sha256 and digest.hexdigest() != sha256:
                raise SetupError(f"{url} has the wrong checksum: {digest.hexdigest()}")
            os.replace(part, target)
            return
        except (OSError, urllib.error.URLError) as error:
            # A page that does not exist will not exist in a moment either.
            missing = isinstance(error, urllib.error.HTTPError) and error.code in (403, 404)
            if attempt == attempts or missing:
                raise SetupError(f"cannot download {url}: {error}") from error
            say(f"  {error}; trying again")
            time.sleep(2**attempt)
        finally:
            part.unlink(missing_ok=True)


def unpack(archive: Path, target: Path) -> None:
    """Unpack to target, without the single directory that most archives have at the top."""
    target.parent.mkdir(parents=True, exist_ok=True)
    # Next to the target, so that the last step is a rename and target is never half full.
    with tempfile.TemporaryDirectory(dir=target.parent, prefix=".u") as scratch:
        inside = Path(scratch) / "x"
        if archive.name.endswith(".zip"):
            with zipfile.ZipFile(archive) as source:
                source.extractall(inside)
        else:
            with tarfile.open(archive) as source:
                source.extractall(inside, filter="data")
        entries = list(inside.iterdir())
        top = entries[0] if len(entries) == 1 and entries[0].is_dir() else inside
        if target.exists():
            shutil.rmtree(target)
        os.replace(top, target)


def tool_directory(tool: Download) -> Path:
    return home() / "tools" / tool.name


def install_download(tool: Download) -> Path:
    directory = tool_directory(tool)
    if not directory.is_dir():
        say(f"Installing {tool.name} into {directory}")
        suffix = ".tar.gz" if tool.url.endswith(".tar.gz") else ".zip"
        archive = home() / "downloads" / (tool.name + suffix)
        fetch(tool.url, archive, tool.sha256)
        unpack(archive, directory)
        archive.unlink()
    return directory


# Tools


def output_of(*command: str) -> str:
    try:
        done = subprocess.run(
            command, capture_output=True, text=True, errors="replace", timeout=60, check=False
        )
    except (OSError, subprocess.TimeoutExpired):
        return ""
    # slangc writes its version to the error stream.
    return (done.stdout or done.stderr) if done.returncode == 0 else ""


def clang_version(program: str) -> tuple[int, ...]:
    """The version of an LLVM-MinGW clang++. Clang for Visual Studio does not fit the presets."""
    text = output_of(program, "--version")
    return version_of(text) if "windows-gnu" in text else ()


@dataclasses.dataclass(frozen=True)
class Tool:
    program: str
    minimum: tuple[int, ...]
    download: Download | None = None  # None: the system has to provide it.
    probe: str = "--version"

    def version(self, program: str) -> tuple[int, ...]:
        if self.program == "clang++":
            return clang_version(program)
        return version_of(output_of(program, self.probe))

    def find(self, exact: tuple[int, ...] = ()) -> tuple[Path, tuple[int, ...]] | None:
        """The program on PATH or in Mosaic's directory that is good enough, and its version."""
        candidates = []
        if found := shutil.which(self.program):
            candidates.append(Path(found))
        if self.download:
            own = tool_directory(self.download) / self.download.bin / (self.program + EXE)
            if own.is_file():
                candidates.append(own)
        for candidate in candidates:
            version = self.version(str(candidate))
            if version and version >= self.minimum and (not exact or version == exact):
                return candidate, version
        return None


GIT = Tool("git", (2, 20))
SLANGC = Tool("slangc", version_of(SLANG_VERSION), SLANG, "-version")
if WINDOWS:
    COMPILER = Tool("clang++", CLANG_MINIMUM, LLVM_MINGW)
    TOOLS = (GIT, Tool("cmake", CMAKE_MINIMUM, CMAKE), Tool("ninja", (1, 10), NINJA), COMPILER, SLANGC)
else:
    # -dumpfullversion, since the text of --version starts with the version of the distribution.
    COMPILER = Tool("g++-14", (14,), probe="-dumpfullversion")
    TOOLS = (GIT, Tool("cmake", CMAKE_MINIMUM), Tool("ninja", (1, 10)), COMPILER, SLANGC)


def header_version(include: Path) -> tuple[int, ...]:
    """The version of the Vulkan headers in an include directory, or an empty tuple."""
    try:
        text = (include / "vulkan/vulkan_core.h").read_text(encoding="utf-8", errors="replace")
    except OSError:
        return ()
    complete = re.search(
        r"define VK_HEADER_VERSION_COMPLETE VK_MAKE_API_VERSION\(\d+, (\d+), (\d+),", text
    )
    patch = re.search(r"define VK_HEADER_VERSION (\d+)", text)
    if not complete or not patch:
        return ()
    return int(complete[1]), int(complete[2]), int(patch[1])


def find_vulkan() -> tuple[Path, tuple[int, ...]] | None:
    """The directory that has include/vulkan and is new enough, in the order CMake looks."""
    places = [Path(sdk) for sdk in (os.environ.get("VULKAN_SDK"),) if sdk]
    places.append(tool_directory(VULKAN_HEADERS))
    if not WINDOWS:
        system = Path("/usr/local") if Path("/usr/local/include/vulkan").is_dir() else Path("/usr")
        places.append(system)
    for place in places:
        version = header_version(place / "include")
        if version >= VULKAN_MINIMUM:
            return place, version
    return None


def missing_apt_packages() -> list[str]:
    listed = subprocess.run(
        ["dpkg-query", "-W", "-f", "${Package} ${Status}\n", *APT_PACKAGES],
        capture_output=True, text=True, check=False,
    ).stdout  # fmt: skip
    installed = {line.split()[0] for line in listed.splitlines() if line.endswith("ok installed")}
    return [package for package in APT_PACKAGES if package not in installed]


def install_system_packages() -> None:
    if not shutil.which("apt-get"):
        say("There is no apt here. Continuing with the programs that are installed.")
        return
    missing = missing_apt_packages()
    if not missing:
        return
    say(f"Installing with apt: {' '.join(missing)}")
    root = [] if os.geteuid() == 0 else ["sudo"]
    if root and not shutil.which("sudo"):
        raise SetupError(f"sudo is missing; run as root: apt-get install {' '.join(missing)}")
    subprocess.run([*root, "apt-get", "update"], check=True)
    if not output_of("apt-cache", "search", "--names-only", r"^g\+\+-14$"):
        raise SetupError("this system has no g++-14 package; it needs Ubuntu 24.04, Debian 13 or newer")
    subprocess.run(
        [*root, "env", "DEBIAN_FRONTEND=noninteractive",
         "apt-get", "install", "-y", "--no-install-recommends", *missing],
        check=True,
    )  # fmt: skip


def check(graphics: bool = True) -> bool:
    """Print what is there and what is not. True when nothing is missing."""
    complete = True

    def line(name: str, found: tuple[Path, tuple[int, ...]] | None, minimum: tuple[int, ...]):
        nonlocal complete
        if found:
            say(f"  ok       {name} {dotted(found[1])}  {found[0]}")
        else:
            complete = False
            say(f"  missing  {name} {dotted(minimum)} or newer")

    for tool in TOOLS:
        line(tool.program, tool.find(), tool.minimum)
    if graphics:
        line("Vulkan headers", find_vulkan(), VULKAN_MINIMUM)
    if not WINDOWS and shutil.which("dpkg-query") and (packages := missing_apt_packages()):
        complete = False
        say(f"  missing  packages: {' '.join(packages)}")
    return complete


def prepend_path(directories: list[Path]) -> None:
    os.environ["PATH"] = os.pathsep.join([*map(str, directories), os.environ.get("PATH", "")])


def merged_path(saved: str, directories: list[str]) -> str:
    """A saved PATH with the directories that it lacks in front."""
    present = {entry.rstrip("\\").lower() for entry in saved.split(";")}
    added = [entry for entry in directories if entry.rstrip("\\").lower() not in present]
    return ";".join([*added, *(entry for entry in saved.split(";") if entry)])


def save_user_path(directories: list[Path]) -> None:
    """Let new terminals, and the editor when it builds a game, find the tools."""
    import winreg

    with winreg.OpenKey(winreg.HKEY_CURRENT_USER, "Environment", 0, winreg.KEY_ALL_ACCESS) as key:
        try:
            # Unexpanded, so that entries such as %USERPROFILE%\bin survive.
            saved, kind = winreg.QueryValueEx(key, "Path")
        except FileNotFoundError:
            saved, kind = "", winreg.REG_EXPAND_SZ
        merged = merged_path(saved, [str(directory) for directory in directories])
        if merged == saved:
            return
        winreg.SetValueEx(key, "Path", 0, kind, merged)
    import ctypes

    # HWND_BROADCAST, WM_SETTINGCHANGE, SMTO_ABORTIFHUNG: running programs read the PATH again.
    ctypes.windll.user32.SendMessageTimeoutW(0xFFFF, 0x1A, 0, "Environment", 2, 5000, None)
    say("Added to the PATH of new terminals: " + ", ".join(map(str, directories)))
    # Windows puts the PATH of the computer before that of the user.
    machine_key = r"SYSTEM\CurrentControlSet\Control\Session Manager\Environment"
    with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, machine_key) as key:
        machine = os.path.expandvars(winreg.QueryValueEx(key, "Path")[0])
    for tool in TOOLS:
        if first := shutil.which(tool.program, path=machine):
            if tool.version(first) < tool.minimum:
                say(older_tool_note(tool, first))


def older_tool_note(tool: Tool, first: str) -> str:
    """What an older program that Windows finds before the one of Mosaic means for the user."""
    if tool is SLANGC:
        # CMake takes only its own version, whatever is on PATH.
        return f"You also have an older slangc, {first}. That is fine: Mosaic builds with its own copy."
    return (
        f"New terminals find {first} first, which is too old for Mosaic. "
        "Update it, or take it off the PATH of the computer."
    )


def has_other_python(path: str) -> bool:
    """True when PATH has a Python that is neither Mosaic's nor the link to the Microsoft Store."""
    for entry in filter(None, path.split(os.pathsep)):
        directory = Path(entry)
        if directory.name.lower() == "windowsapps" or directory.is_relative_to(home()):
            continue
        if (directory / f"python{EXE}").is_file():
            return True
    return False


def create_shortcut(program: Path, link: Path) -> bool:
    """Make a Windows shortcut that starts a program in its own directory."""
    link.parent.mkdir(parents=True, exist_ok=True)
    script = (
        "$ErrorActionPreference = 'Stop'; "
        "$link = (New-Object -ComObject WScript.Shell).CreateShortcut($env:MOSAIC_LINK); "
        "$link.TargetPath = $env:MOSAIC_PROGRAM; "
        "$link.WorkingDirectory = Split-Path $env:MOSAIC_PROGRAM; "
        "$link.Save()"
    )
    try:
        done = subprocess.run(
            ["powershell", "-NoProfile", "-NonInteractive", "-Command", script],
            env={**os.environ, "MOSAIC_LINK": str(link), "MOSAIC_PROGRAM": str(program)},
            capture_output=True, timeout=60, check=False,
        )  # fmt: skip
    except (OSError, subprocess.TimeoutExpired):
        return False
    return done.returncode == 0 and link.is_file()


def link_program(program: Path, directory: Path) -> None:
    """Link a program into the directory where Linux distributions look for those of a user."""
    link = directory / program.name
    if link.is_symlink() and link.resolve().is_relative_to(home().resolve()):
        link.unlink()  # From an earlier version.
    elif link.is_symlink() or link.exists():
        say(f"{link} is not from this setup and stays; Mosaic needs {program}")
        return
    directory.mkdir(parents=True, exist_ok=True)
    link.symlink_to(program)
    if str(directory) not in os.environ.get("PATH", "").split(os.pathsep):
        say(f"Log in again, or add {directory} to your PATH, so that the editor finds {link.name}.")


def install_tools(exact: tuple[int, ...] = (), save_path: bool = True) -> dict[str, Path]:
    """Install what is missing and put everything on this process's PATH."""
    if not WINDOWS:
        install_system_packages()
    programs, own, saved = {}, [], []
    for tool in TOOLS:
        wanted = exact if tool is COMPILER else ()
        present = shutil.which(tool.program)
        # install.ps1 puts its git on the PATH of this process only, so Mosaic's own do not count.
        usable = (
            bool(present)
            and not Path(present).is_relative_to(home())
            and tool.version(present) >= tool.minimum
        )
        found = tool.find(wanted)
        if not found and tool.download:
            install_download(tool.download)
            found = tool.find(wanted)
        if not found:
            need = f"exactly {dotted(wanted)}" if wanted else f"{dotted(tool.minimum)} or newer"
            raise SetupError(f"{tool.program} {need} was not found; install it and run this again")
        programs[tool.program] = found[0]
        if found[0].is_relative_to(home()):
            own.append(found[0].parent)
            # A published SDK may need another compiler than the usable one that is there already.
            if not usable:
                saved.append(found[0].parent)
    python = Path(sys.executable)
    if WINDOWS and python.is_relative_to(home()) and not has_other_python(os.environ.get("PATH", "")):
        saved.append(python.parent)
    vulkan = find_vulkan()
    if not vulkan:
        install_download(VULKAN_HEADERS)
        vulkan = find_vulkan()
    if not vulkan:
        raise SetupError("the Vulkan headers were not installed")
    os.environ["VULKAN_SDK"] = str(vulkan[0])
    programs["vulkan"] = vulkan[0]
    if own:
        prepend_path(own)
    if saved and save_path:
        if WINDOWS:
            save_user_path(saved)
        else:
            link_program(programs[SLANGC.program], Path.home() / ".local/bin")
    return programs


# Building


def run(*command: str | Path, cwd: Path = ROOT, what: str) -> None:
    try:
        subprocess.run([str(part) for part in command], cwd=cwd, check=True)
    except (OSError, subprocess.CalledProcessError) as error:
        raise SetupError(f"{what} failed: {error}") from error


def memory_gib() -> float:
    if WINDOWS:
        import ctypes

        kib = ctypes.c_ulonglong()
        ctypes.windll.kernel32.GetPhysicallyInstalledSystemMemory(ctypes.byref(kib))
        return kib.value / (1 << 20)
    return os.sysconf("SC_PAGE_SIZE") * os.sysconf("SC_PHYS_PAGES") / (1 << 30)


def job_count(jobs: int, memory: float) -> int:
    """Fewer jobs on a computer whose memory they would not fit in, as the system then ends them."""
    return max(1, min(jobs, int(memory / GIB_PER_JOB))) if memory > 0 else jobs


def remove_stale_build(source: Path, preset: str) -> None:
    """A build directory that was copied or moved holds paths of its old place."""
    build = source / "build" / preset
    cache = build / "CMakeCache.txt"
    if not cache.is_file():
        return
    text = cache.read_text(encoding="utf-8", errors="replace")
    configured = re.search(r"^CMAKE_HOME_DIRECTORY:INTERNAL=(.*)$", text, re.MULTILINE)
    if configured and Path(configured[1]) != source:
        say(f"Removing {build}, which was configured in {configured[1]}")
        shutil.rmtree(build)


def configure_and_build(source: Path, preset: str, jobs: int) -> None:
    remove_stale_build(source, preset)
    run("cmake", "--preset", preset, cwd=source, what=f"configuring {preset}")
    run(
        "cmake", "--build", "--preset", preset, "--parallel", str(jobs),
        cwd=source, what=f"building {preset}",
    )  # fmt: skip


def build_engine(preset: str, jobs: int) -> None:
    with acquire_build_lock(
        timeout=3600.0,
        metadata={"presets": [preset], "task": "setup"},
        on_wait=lambda holder: say(f"Waiting for another build to end ({holder})"),
    ):
        configure_and_build(ROOT, preset, jobs)


def check_space(path: Path) -> None:
    free = shutil.disk_usage(path).free / (1 << 30)
    if free < BUILD_GIB:
        raise SetupError(f"{path} has {free:.0f} GiB free; a build needs about {BUILD_GIB} GiB")


def toolchain_file(
    compiler: Path, sdk: Path, build_type: str, vulkan: Path | None = None, slangc: Path | None = None
) -> str:
    """A CMake toolchain file that finds the SDK and compiles with the compiler it was built with."""
    c_name = compiler.name.replace("clang++", "clang").replace("g++", "gcc")
    prefixes = [sdk.as_posix()] + ([vulkan.as_posix()] if vulkan else [])
    lines = [
        "# Written by scripts/setup.py for this computer:",
        "#   cmake -S . -B build -G Ninja -DCMAKE_TOOLCHAIN_FILE=<this file>",
        f'set(CMAKE_C_COMPILER "{compiler.with_name(c_name).as_posix()}")',
        f'set(CMAKE_CXX_COMPILER "{compiler.as_posix()}")',
        f'set(CMAKE_BUILD_TYPE_INIT "{build_type}")',
        *(f'list(APPEND CMAKE_PREFIX_PATH "{prefix}")' for prefix in prefixes),
    ]
    if slangc:
        lines.append(f'set(MOSAIC_SLANGC_EXECUTABLE "{slangc.as_posix()}" CACHE FILEPATH "")')
    return "\n".join(lines) + "\n"


def finish_sdk(sdk: Path, programs: dict[str, Path], build_type: str, templates: Path) -> Path:
    """Write the toolchain file, then build and run the starter project with it."""
    toolchain = sdk / "toolchain.cmake"
    toolchain.write_text(
        toolchain_file(
            programs[COMPILER.program], sdk, build_type, programs["vulkan"], programs[SLANGC.program]
        ),
        encoding="utf-8", newline="\n",
    )  # fmt: skip
    say(f"Checking the SDK with {templates / 'mosaic-starter'}")
    build = ROOT / "build" / "setup-check"
    if build.exists():
        shutil.rmtree(build)
    run(
        "cmake", "-S", templates / "mosaic-starter", "-B", build, "-G", "Ninja",
        f"-DCMAKE_TOOLCHAIN_FILE={toolchain.as_posix()}",
        what="configuring the starter project",
    )  # fmt: skip
    run("cmake", "--build", build, what="building the starter project")
    if WINDOWS:
        prepend_path([sdk / "bin"])
    run(build / f"mosaic_starter{EXE}", cwd=build, what="running the starter project")
    shutil.rmtree(build)
    return toolchain


def build_from_source(programs: dict[str, Path], jobs: int, shortcut: bool) -> None:
    check_space(ROOT)
    say("Building the engine. The first time takes a while.")
    build_engine(SDK_PRESET, jobs)
    sdk = ROOT / "sdk"
    run(
        sys.executable, "scripts/install_sdk.py", "--preset", SDK_PRESET, "--prefix", sdk,
        what="installing the SDK",
    )  # fmt: skip
    toolchain = finish_sdk(sdk, programs, "Debug", ROOT / "templates")
    say("Building the editor.")
    configure_and_build(ROOT / "editor", EDITOR_PRESET, jobs)
    editor = ROOT / "editor/build" / EDITOR_PRESET / "bin" / f"mosaic_editor{EXE}"
    in_menu = False
    if WINDOWS and shortcut:
        menu = Path(os.environ["APPDATA"]) / "Microsoft/Windows/Start Menu/Programs"
        in_menu = create_shortcut(editor, menu / "Mosaic Editor.lnk")
        if not in_menu:
            say("The Start menu shortcut of the editor could not be made.")
    say()
    say("Mosaic is ready.")
    if in_menu:
        say('  Editor  "Mosaic Editor" in the Start menu, or')
        say(f"          {editor}")
    else:
        say(f"  Editor  {editor}")
    say(f"  SDK     {sdk}")
    show_next_step(toolchain, ROOT / "templates")


def next_step(toolchain: Path, templates: Path) -> list[str]:
    """The commands that copy a template, build it and run it."""
    # Releases up to 0.2.0 have only the starter, which opens no window.
    name = "mosaic-game" if (templates / "mosaic-game").is_dir() else "mosaic-starter"
    program = name.replace("-", "_")
    copy = "Copy-Item -Recurse" if WINDOWS else "cp -r"
    return [
        f'{copy} "{templates / name}" "$HOME/my-game"',
        'cd "$HOME/my-game"',
        f'cmake -S . -B build -G Ninja "-DCMAKE_TOOLCHAIN_FILE={toolchain.as_posix()}"',
        "cmake --build build",
        f"./build/{program}{EXE}",
    ]


def show_next_step(toolchain: Path, templates: Path) -> None:
    say()
    say(f"To make and run your first game, open a new {'PowerShell window' if WINDOWS else 'terminal'}:")
    for command in next_step(toolchain, templates):
        say(f"  {command}")


# Published SDKs


@dataclasses.dataclass(frozen=True)
class Asset:
    name: str
    url: str
    version: str
    compiler: tuple[int, ...]

    @property
    def stem(self) -> str:
        return self.name.removesuffix(".zip").removesuffix(".tar.gz")


def choose_asset(assets: dict[str, str], system: str, machine: str) -> Asset | None:
    """The SDK for a system among the files of a release, by the names of package_sdk.py."""
    cpu = {"amd64": "x86_64", "x86_64": "x86_64"}.get(machine.lower(), machine.lower())
    pattern = re.compile(
        rf"{package_sdk.ARCHIVE_PREFIX}(?P<version>[\w.]+)-{system}-{cpu}-"
        r"(?:llvm-mingw-clang|gcc)-(?P<compiler>[\d.]+)-[\w-]+?\.(?:zip|tar\.gz)"
    )
    for name, url in assets.items():
        if found := pattern.fullmatch(name):
            return Asset(name, url, found["version"], version_of(found["compiler"]))
    return None


def parse_checksums(text: str) -> dict[str, str]:
    return {name: digest for digest, name in re.findall(r"^([0-9a-f]{64}) [ *](.+)$", text, re.M)}


def fetch_templates(tag: str, target: Path) -> None:
    """The templates of a release. Those of a newer checkout may need functions that it lacks."""
    if target.is_dir():
        return
    with tempfile.TemporaryDirectory(dir=target.parent, prefix=".t") as scratch:
        clone = Path(scratch) / "c"
        run(
            "git", "-c", "advice.detachedHead=false", "clone", "--quiet", "--depth", "1",
            "--filter=blob:none", "--sparse", "--branch", tag,
            f"https://github.com/{REPOSITORY}.git", clone,
            what="fetching the templates",
        )  # fmt: skip
        run("git", "sparse-checkout", "set", "templates", cwd=clone, what="fetching the templates")
        os.replace(clone / "templates", target)


def use_release(version: str, save_path: bool) -> None:
    api = f"https://api.github.com/repos/{REPOSITORY}/releases/"
    api += "latest" if version == "latest" else f"tags/v{version.removeprefix('v')}"
    downloads = home() / "downloads"
    try:
        fetch(api, downloads / "release.json")
    except SetupError as error:
        if "HTTP Error 404" not in str(error):
            raise
        raise SetupError(f"{REPOSITORY} has published no release '{version}'") from error
    release = json.loads((downloads / "release.json").read_text(encoding="utf-8"))
    files = {asset["name"]: asset["browser_download_url"] for asset in release["assets"]}
    asset = choose_asset(files, "windows" if WINDOWS else "linux", platform.machine())
    if not asset or package_sdk.CHECKSUMS not in files:
        raise SetupError(
            f"release {release['tag_name']} has no SDK for this computer; build it from source "
            "by running this without --release"
        )
    # libc++ fits only the release of Clang it came with; libstdc++ fits each GCC 14.
    programs = install_tools(exact=asset.compiler if WINDOWS else (), save_path=save_path)
    sdk = home() / "sdk" / asset.version
    if not (sdk / "lib/cmake/Mosaic/MosaicConfig.cmake").is_file():
        say(f"Downloading {asset.name}")
        fetch(files[package_sdk.CHECKSUMS], downloads / package_sdk.CHECKSUMS)
        listed = parse_checksums((downloads / package_sdk.CHECKSUMS).read_text(encoding="utf-8"))
        if asset.name not in listed:
            raise SetupError(f"{package_sdk.CHECKSUMS} does not list {asset.name}")
        archive = downloads / asset.name
        fetch(asset.url, archive, listed[asset.name])
        unpack(archive, sdk)
        archive.unlink()
    fetch_templates(release["tag_name"], sdk / "templates")
    toolchain = finish_sdk(sdk, programs, "Release", sdk / "templates")
    say()
    say(f"The SDK of Mosaic {asset.version} is ready.")
    say(f"  SDK        {sdk}")
    show_next_step(toolchain, sdk / "templates")


def main() -> int:
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--check", action="store_true", help="say what is missing, change nothing")
    mode.add_argument("--tools-only", action="store_true", help="install the tools, build nothing")
    mode.add_argument("--preset", choices=PRESETS, help="build this engine preset")
    mode.add_argument(
        "--release", nargs="?", const="latest", metavar="VERSION", help="use a published SDK"
    )
    parser.add_argument("--jobs", type=int, help="compile this many files at once")
    parser.add_argument(
        "--no-path",
        action="store_true",
        help="leave your PATH, Start menu and ~/.local/bin as they are",
    )
    args = parser.parse_args()
    try:
        if not WINDOWS and not sys.platform.startswith("linux"):
            raise SetupError("Mosaic supports Windows and Linux; see .github/SUPPORT.md")
        if not WINDOWS and platform.machine() != "x86_64":
            raise SetupError(f"Mosaic supports x86-64 Linux, and this is {platform.machine()}")
        if args.check:
            return 0 if check() else 1
        jobs = args.jobs or job_count(default_jobs(), memory_gib())
        if args.release:
            use_release(args.release, not args.no_path)
            return 0
        programs = install_tools(save_path=not args.no_path)
        if args.tools_only:
            say("The tools are ready:")
            return 0 if check() else 1
        if args.preset:
            build_engine(args.preset, jobs)
            say(f"The programs are in {ROOT / 'build' / args.preset / 'bin'}")
        else:
            build_from_source(programs, jobs, shortcut=not args.no_path)
    except KeyboardInterrupt:
        say("\nStopped. Run the same command again to go on.")
        return 130
    except (SetupError, OSError, BuildLockTimeoutError, subprocess.CalledProcessError) as error:
        print(f"\nsetup: {error}\nRun the same command again to go on from here.", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
