# Install & Build

This guide covers toolchain prerequisites, building Mosaic with its CMake presets, running the test suite and samples, and consuming Mosaic from an external C++23 project via `find_package(Mosaic CONFIG REQUIRED)`.

## One-command setup

```powershell
# Windows 10 or 11, in PowerShell; no administrator rights needed
irm https://raw.githubusercontent.com/Ayxanb/Mosaic/main/install.ps1 | iex
```

```bash
# Ubuntu 24.04, Debian 13 or newer
curl -fsSL https://raw.githubusercontent.com/Ayxanb/Mosaic/main/install.sh | sh
```

Ubuntu Desktop has no `curl` at first; `wget -qO- https://raw.githubusercontent.com/Ayxanb/Mosaic/main/install.sh | sh` does the same.

These get git and Python if they are missing, clone Mosaic into `Mosaic` in your home directory (or `MOSAIC_DIR`), and start `scripts/setup.py`. In a checkout, start that script yourself:

| Command | What it does |
|---|---|
| `python scripts/setup.py` | Installs missing tools, builds the SDK into `sdk/` and the editor against it |
| `python scripts/setup.py --release` | Downloads the latest published SDK and the compiler it needs. No engine build and no editor. `--release 0.2.0` picks a version |
| `python scripts/setup.py --preset <name>` | Builds one engine preset instead |
| `python scripts/setup.py --tools-only` | Installs the tools and builds nothing |
| `python scripts/setup.py --check` | Says what is missing and changes nothing |

On Linux the program is called `python3`. Finished steps are skipped, so the same command goes on after an error. At the end the script builds and runs `templates/mosaic-starter` against the SDK, so an SDK that it calls ready works.

What it changes on your computer:

- **Windows:** missing tools are unpacked into `%LOCALAPPDATA%\Mosaic\tools` and added to your user `PATH`, which terminals see that you open afterwards. The editor gets a shortcut in the Start menu. `--no-path` leaves both out. To remove everything, delete that directory, its entries in your `PATH`, the shortcut and the clone.
- **Linux:** missing packages are installed with `apt`, which may ask for your password. The Vulkan headers go into `~/.local/share/mosaic/tools`, since those of the distributions are too old, and so does the shader compiler, with a link to it in `~/.local/bin` (`--no-path` leaves the link out).
- `MOSAIC_HOME` chooses another directory for the tools and published SDKs. Downloaded archives have to match a checksum.

On a Linux distribution without `apt`, install the tools under [Prerequisites](#prerequisites) and the packages listed at the top of `scripts/setup.py` first. macOS is not supported.

### Start your own game

At the end the script prints the commands that copy `templates/mosaic-game`, a small 3D game, and build and run it. Enter them in a new terminal, since one that was open before the setup does not find the new tools. With `--release` the template is that of the release; `0.2.0` has only `mosaic-starter`, which prints a line and opens no window. The script also leaves a `toolchain.cmake` in the SDK. It names the compiler that the SDK was built with and the place of the SDK, so a project needs nothing else:

```sh
cmake -S . -B build -G Ninja -DCMAKE_TOOLCHAIN_FILE=<sdk>/toolchain.cmake
cmake --build build
```

## Prerequisites

| Requirement | Windows | Linux |
|---|---|---|
| **Compiler** | LLVM-MinGW Clang (primary) or MSVC | GCC 13+ or Clang 17+; the `linux-gcc14-*` presets expect GCC 14 |
| **Build tools** | CMake 3.25+ and Ninja | CMake 3.25+ and Ninja |
| **Python** | Python 3, for `scripts/verify.py` | Python 3 |
| **Graphics** (graphical Vulkan presets only) | Vulkan SDK `1.4.321` or newer | Vulkan headers and loader |
| **Shader compiler** (presets that compile shaders) | `slangc` `2026.21` or newer | `slangc` `2026.21` or newer |

CMake fetches SDL3 itself. `scripts/setup.py` installs `slangc` when the one on `PATH` is older than `2026.21`, as the one in a Vulkan SDK can be. An engine build uses an installed `slangc` only when it is exactly `2026.21`, and downloads that version otherwise, so you do not have to install it yourself.

Headless presets (`win-mingw-headless`, `linux-gcc14-headless`) build no graphics modules and need no Vulkan SDK, SDL3, `slangc` or window-system packages. The other Null-RHI presets build the graphics modules without a GPU: `win-mingw-null-debug` and `linux-gcc14-debug` fetch SDL3 and `slangc` (on Linux also install the X11 or Wayland development packages), while `linux-clang-asan-ubsan` and `linux-clang-tsan` fetch SDL3 only. `.github/workflows/ci.yml` lists the exact Ubuntu packages.

## Platform and GPU support

CI runs on Windows and Linux without hardware GPUs; `win-mingw-profile`, `win-mingw-shared-profile` and hardware GPU testing are local only. The build also accepts macOS (`AppleClang` 16+), which is not built or tested in CI. There is no console support: a port has to add its sources under `engine/src/platform`. For the full per-job CI matrix and pinned toolchain versions, see [CI Baselines](../reference/ci-baselines.md); for OS/toolchain minimums and Vulkan support policy, see [SUPPORT.md](../../.github/SUPPORT.md).

A graphical program needs a device with **Vulkan 1.3 or newer** and the features listed in [SUPPORT.md](../../.github/SUPPORT.md#vulkan). The list is checked in `engine/src/rhi/vulkan/vk_rhi_device.cpp`; a device that lacks one is rejected at startup. Which GPU models and drivers work is not recorded anywhere in the repository.

## CMake Presets

All presets live in `CMakePresets.json` and build strictly into `build/<preset>/` with executables placed in `build/<preset>/bin/`.

| Preset | Platform | Build Type | RHI Backend | Intended Use |
|---|---|---|---|---|
| `win-mingw-debug` | Windows | Debug | Vulkan | Primary dev: DWARF symbols, samples, `mosaic_tests` |
| `win-mingw-profile` | Windows | RelWithDebInfo | Vulkan | Optimized profiling with CodeView + PDB |
| `win-mingw-shipping` | Windows | Release | Vulkan | Static ThinLTO release binary (`MOSAIC_BUILD_TESTS=OFF`) |
| `win-mingw-shared-debug` | Windows | Debug | Vulkan | Engine modules as DLLs |
| `win-mingw-shared-profile` | Windows | RelWithDebInfo | Vulkan | Optimized engine modules as DLLs, for an optimized editor that loads game code |
| `win-mingw-null-debug` | Windows | Debug | Null | Render pass tests that need no GPU |
| `win-mingw-headless` | Windows | Debug | Null | Zero-graphics server and CI verification |
| `linux-gcc14-debug` | Linux | Debug | Null | Linux GCC 14 Null-RHI verification under `-fno-exceptions -fno-rtti` |
| `linux-gcc14-headless` | Linux | Debug | Null | Zero-graphics server and CI verification; needs no SDL3, X11, or Wayland |
| `linux-gcc14-modules-off` | Linux | Debug | Null | Checks that the build works without the audio, AI, input, stats and scene modules, and without precompiled headers |
| `linux-gcc14-shared-debug` | Linux | Debug | Null | Engine modules as shared objects |
| `linux-vulkan-debug` | Linux | Debug | Vulkan | Linux GCC 14 Vulkan graphical build + tests |
| `linux-vulkan-shared-debug` | Linux | Debug | Vulkan | Linux Vulkan engine modules as shared objects |
| `linux-vulkan-shipping` | Linux | Release | Vulkan | Optimized static Linux Vulkan release binary (`MOSAIC_BUILD_TESTS=OFF`) |
| `linux-clang-asan-ubsan` | Linux | RelWithDebInfo | Null | ASan + LSan + UBSan verification |
| `linux-clang-tsan` | Linux | RelWithDebInfo | Null | Isolated ThreadSanitizer verification |
| `win-msvc-debug` | Windows | Debug | Vulkan | Secondary MSVC CI lane |

## Quick Build & Run

Prefer `scripts/verify.py` over raw `cmake` invocations because it reuses warm `build/<preset>` caches, serializes concurrent builds with `build/.verify-build.lock`, and captures structured logs under `build/verify/`.

```powershell
# Zero-compile checks (docs, layering, header firewall, comments, hygiene, script tests)
python scripts/verify.py --checks-only

# Configure, build, and test graphical + headless Windows presets
python scripts/verify.py --preset win-mingw-debug --preset win-mingw-headless
```

Run built executables from `build/win-mingw-debug/bin/`:

```powershell
./build/win-mingw-debug/bin/mosaic_hello_3d.exe
./build/win-mingw-debug/bin/mosaic_hello_2d.exe
./build/win-mingw-debug/bin/mosaic_vulkan_sandbox.exe
./build/win-mingw-debug/bin/mosaic_fps_sample.exe
./build/win-mingw-debug/bin/mosaic_fps_sample.exe --mod overdrive_patch
./build/win-mingw-debug/bin/mosaic_tps_sample.exe
```

On Linux:

```bash
python3 scripts/verify.py --preset linux-gcc14-headless
./build/linux-gcc14-headless/bin/mosaic_headless
./build/linux-gcc14-headless/bin/mosaic_tests

# Graphical samples need a Vulkan GPU and the linux-vulkan-debug preset
python3 scripts/verify.py --preset linux-vulkan-debug
./build/linux-vulkan-debug/bin/mosaic_hello_2d
```

To build one program while you work, name it: `python scripts/verify.py --build-only --preset win-mingw-debug --target mosaic_hello_2d`.

### Building the Mosaic Editor (`editor/`)

The first-party desktop editor in [`editor/`](../../editor/README.md) links an installed shared Mosaic SDK (`sdk/` at the repository root by default):

```powershell
# 1. Build and install a shared Mosaic SDK to ./sdk
python scripts/verify.py --build-only --preset win-mingw-shared-debug
python scripts/install_sdk.py --preset win-mingw-shared-debug --prefix sdk

# 2. Configure, build, test, and run the editor. Its presets have the names of the engine's, so
#    these commands must run in editor/.
cd editor
cmake --preset win-mingw-debug
cmake --build --preset win-mingw-debug
ctest --preset win-mingw-debug --output-on-failure
./build/win-mingw-debug/bin/mosaic_editor.exe
```

See [`editor/README.md`](../../editor/README.md) for Linux/macOS editor presets, `CMakeUserPresets.json` overrides, and hot-reloadable game libraries.

## Key `MOSAIC_ENABLE_*` CMake Options

Mosaic follows a pay-only-for-what-you-use module model. `engine/modules.json` declares the module options and `cmake/MosaicOptions.cmake` the others; presets override some of them (headless turns graphics and importers off, shipping turns off importers, file watching and tests).

Turning a module off also turns off every module that needs it, and CMake prints which. The [dependency diagram](../ARCHITECTURE.md#acyclic-dependency-dag) shows what needs what; `input` and `stats` need only modules that are always on.

| Option | Default | Controls |
|---|---|---|
| `MOSAIC_ENABLE_ECS` | `ON` | `mosaic::ecs`, `mosaic::serialize` |
| `MOSAIC_ENABLE_SCENE` | `ON` | `mosaic::scene` (requires `ECS`) |
| `MOSAIC_ENABLE_RHI` | `ON` | `mosaic::rhi` (Vulkan or Null) |
| `MOSAIC_ENABLE_GFX` | `ON` | `mosaic::gfx` (`RenderContext`, `FrameGraph`, `HudRenderer`) |
| `MOSAIC_ENABLE_UI` | `ON` | `mosaic::ui` (layout, style sheets, focus, widgets; headless-safe; requires `ECS`) |
| `MOSAIC_ENABLE_GFX_2D` | `ON` | `mosaic::gfx_2d` (sprites, tilemaps, UI drawing, `Renderer2DPass`; requires `UI`) |
| `MOSAIC_ENABLE_GFX_3D` | `ON` | `mosaic::gfx_3d` (`GpuScene`, `ForwardPbrPass`, CSM, SSAO, TAA, etc.) |
| `MOSAIC_ENABLE_PHYSICS` | `ON` | `mosaic::physics` (Jolt Physics; requires `ECS`) |
| `MOSAIC_ENABLE_AUDIO` | `ON` | `mosaic::audio` (miniaudio; requires `ECS`) |
| `MOSAIC_ENABLE_ANIMATION` | `ON` | `mosaic::animation` (headless-safe; requires `ECS`) |
| `MOSAIC_ENABLE_ANIM_GFX` | `ON` | `mosaic::anim_gfx` (GPU compute skinning bridge) |
| `MOSAIC_ENABLE_STANDALONE` | `ON` | `mosaic::standalone` (runs one project in its own window; requires `GFX_2D`, `GFX_3D` and `SCENE`) |
| `MOSAIC_ENABLE_AI` | `ON` | `mosaic::ai` (Recast/Detour, crowd, BT, nav grids; requires `ECS`) |
| `MOSAIC_ENABLE_INPUT` | `ON` | `mosaic::input` (`ActionMap` and bindings) |
| `MOSAIC_ENABLE_STATS` | `ON` | `mosaic::stats` (frame-time percentiles) |
| `MOSAIC_ENABLE_TRACY` | `OFF` | Tracy profiler integration |
| `MOSAIC_ENABLE_SLANG_SHADERS` | `ON` | Offline `.slang` → `.spv` compilation |
| `MOSAIC_ENABLE_IMPORTERS` | `ON` | Assimp import of `.fbx`, `.obj` and other source formats |
| `MOSAIC_ENABLE_FILE_WATCHER` | `ON` | File watching for asset hot reload |
| `MOSAIC_BUILD_TESTS` | `ON` | `mosaic_tests` |
| `MOSAIC_BUILD_EXAMPLES` | `ON` at top level | The programs in `examples/`; an SDK build does not need them |
| `MOSAIC_BUILD_TOOLS` | `ON` | `mosaic-cook`; the graphical samples need it |
| `MOSAIC_DETERMINISTIC_FP` | `OFF` | Strict FP contraction (`-ffp-contract=off` / `/fp:strict`) |
| `MOSAIC_PCH` | `ON` at top level | Precompile standard library headers for first-party targets |
| `MOSAIC_RHI_BACKEND` | `vulkan` / `null` | `vulkan` when `RHI` + `GFX` are `ON`, else `null` |
| `MOSAIC_LINK_MODE` | `STATIC` | `STATIC` or `SHARED` |

`MOSAIC_LINK_MODE=SHARED` builds each engine module as a DLL or shared object (presets `win-mingw-shared-debug`, `win-mingw-shared-profile`, `linux-gcc14-shared-debug`). On Windows, a game that links a shared SDK needs `<sdk>/bin` on `PATH`, or `mosaic_add_game_content`, which copies the DLLs next to its executable.

## Use Mosaic from your own project

A game lives in its own repository and links an installed Mosaic.

### 1. Install the SDK

Build a preset, then install it to a folder:

```powershell
python scripts/verify.py --build-only --preset win-mingw-debug
cmake --install build/win-mingw-debug --prefix C:/sdk/mosaic
```

The folder gets the headers, libraries, CMake package files, `mosaic-cook`, the fetched SDL3, and the engine content under `share/mosaic/`. Build the game with the same compiler and a matching build type; there is no binary compatibility across toolchains.

### 2. Your game's `CMakeLists.txt`

```cmake
cmake_minimum_required(VERSION 3.25)
project(MyGame LANGUAGES C CXX)

find_package(Mosaic CONFIG REQUIRED COMPONENTS app assets ecs)

add_executable(my_game src/main.cpp)
target_compile_features(my_game PRIVATE cxx_std_23)
target_link_libraries(my_game PRIVATE mosaic::app mosaic::assets mosaic::ecs)

# Puts content/engine and your packs next to the program, and packages the game on `cmake --install`.
mosaic_add_game_content(my_game PACKS content/mygame)
```

```powershell
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug -DCMAKE_PREFIX_PATH=C:/sdk/mosaic
cmake --build build
```

`CMAKE_BUILD_TYPE` must match the SDK: `Debug` for an SDK from a debug preset, `Release` or `RelWithDebInfo` for one from a shipping or profile preset. `find_package` refuses the other kind.

Add the modules you use to both lists, for example `scene`, `rhi` and `gfx_3d`. The [Module Catalog](../reference/module-catalog.md) lists them. With GCC and Clang the imported targets add `-fno-exceptions -fno-rtti` to your code, because the engine's inline code has to be compiled the same way on both sides; code that needs exceptions or RTTI belongs in a target that does not link Mosaic. The MSVC equivalents `/EHs-c- /GR-` are added too. Warning flags are not. For your own Slang shaders the package provides `mosaic_add_slang_shader(NAME ... SOURCE ... OUTPUT_DIR ... STAGES vertex fragment)`.

### 3. Mount your content

Mount the engine pack, then your own. Build the path from `argv[0]`, so the game works whatever the current directory is:

```cpp
#include <filesystem>
#include <string>

#include <mosaic/assets/assets.hpp>

mosaic::VoidResult MountContent(mosaic::Assets &assets, const char *argv0) {
  MOSAIC_TRY(assets.MountEngineDefaults(argv0));
  const std::filesystem::path exe_dir = std::filesystem::absolute(argv0).parent_path();
  const std::string game = (exe_dir / "content" / "mygame").string();
  MOSAIC_TRY(assets.MountPack(game));
  return {};
}
```

`content/mygame/pack.json` needs at least an `id`, a `version`, a `host_api` range and a `load_order` above `0`; see [Assets & Modding](../guides/assets-and-modding.md).

### 4. Ship it

1. Build both Mosaic and the game for release. The `win-mingw-shipping` preset gives a static ThinLTO SDK with importers and file watching off; build and install it the same way as above.
   Cook `.fbx`/`.obj` sources to `.glb` first, with `mosaic-cook cook-mesh` from a development build.
2. `cmake --install build --prefix dist` writes a folder with the program, the runtime libraries it loads, `content/` and Mosaic's license notices. Zip it, or point your installer at it. This needs `mosaic_add_game_content` in your `CMakeLists.txt`. For the project of the editor, pass its directory as `PROJECT` instead of `PACKS`.
3. Optionally zip your packs with `mosaic-cook pack-zip`; pass the `.zip` path to `MountPack`.
4. Run the folder on a machine without your toolchain.

Logs and crash dumps go to the player's user data directory; see [Debugging & Profiling](../guides/debugging-and-profiling.md). `scripts/package_release.py` packages the bundled samples.

### What is verified

`python scripts/verify_sdk.py --preset <preset>` installs the SDK, relocates it, and builds and runs the external projects in `tests/sdk_consumers/` against it: headless, 2D, 3D with `mosaic_add_slang_shader`, physics and audio, as far as the SDK's features allow (the preset must be built first). It also builds both projects in `templates/` and a program of `mosaic::standalone`, installs them as a player would get them and runs them without the toolchain on `PATH`. `mosaic-game` opens a window, so it only runs with `--windowed`, which also rejects a game that draws nothing; CI does that on Lavapipe.

Name the modules you link in `find_package(Mosaic CONFIG REQUIRED COMPONENTS ...)`: only their external packages are searched. Without `COMPONENTS`, all are.
