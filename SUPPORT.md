# Support

Questions, bug reports and feature requests go to the repository's issue tracker. Security problems do not; see [SECURITY.md](SECURITY.md). There is no paid support and no response time is promised.

## Operating systems

| System | Status |
|---|---|
| Windows | Supported |
| Linux | Supported |
| macOS | Not supported. Not built or tested in CI |
| Consoles, mobile | No ports |

## Toolchains

C++23, CMake 3.25 or newer, Ninja for the presets, and Python 3 for the scripts.

| Compiler | Minimum enforced by CMake | Tested in CI |
|---|---|---|
| LLVM-MinGW Clang (Windows, primary) | Clang 17 | release `20250402`, UCRT, x86_64 |
| GCC (Linux) | 13 | GCC 14 on Ubuntu 24.04 |
| Clang (Linux) | 17 | the Ubuntu 24.04 `clang` package, for the sanitizer builds |
| MSVC (Windows) | none | the current `windows-latest` compiler; builds and runs `mosaic_tests` only |

Versions between the minimum and the tested one may work and are not verified. The engine has no binary compatibility across toolchains; build the engine, your game and your modules with the same one.

## SDK archives

Tagged releases publish a Windows SDK built with `win-mingw-shipping` and a Linux SDK built with `linux-vulkan-shipping`, each checked by the SDK consumers before publication. Use the compiler and version named in the archive.

## Vulkan

Graphical builds need Vulkan 1.4 headers to compile; CI uses SDK 1.4.309.0.

At run time a graphical program needs a loader and a device with **Vulkan 1.3 or newer** and these features: dynamic rendering, synchronization2, timeline semaphores, buffer device address, scalar block layout, indirect draw count, multi-draw indirect, draw-indirect first instance, shader draw parameters, and descriptor indexing with partially bound, update-after-bind and runtime-sized arrays. A device that lacks one is skipped, and device creation fails if none qualifies. The exact list is in `engine/src/rhi/vulkan/vk_rhi_device.cpp`. Vulkan 1.4 features are used when present.

Headless builds need no Vulkan, SDL3 or window system.

## What is tested and what only builds

CI machines have no hardware GPU.

| Configuration | In CI |
|---|---|
| `linux-gcc14-debug`, `linux-gcc14-shared-debug` | build, tests, SDK consumers (Null RHI) |
| `linux-gcc14-headless` | build, tests, binary inspection, SDK consumers |
| `linux-clang-asan-ubsan`, `linux-clang-tsan` | build and tests |
| `linux-vulkan-debug` (Mesa Lavapipe, software) | build, tests, a short run of every sample, SDK consumers |
| `win-mingw-debug`, `win-mingw-shared-debug` | build, tests, SDK consumers; samples are compiled but not run |
| `win-mingw-null-debug` | build and tests |
| `win-mingw-headless` | build, tests, binary inspection, SDK consumers |
| `win-msvc-debug` | `mosaic_tests` only |
| `win-mingw-shipping` | build, binary inspection, sample packaging; nothing is run |
| `win-mingw-profile` | **local only** |
| Any hardware GPU or driver | **local only** |

Which GPU models and drivers work is not recorded in the repository. [CI Baselines](docs/reference/ci-baselines.md) describes each job; [Install & Build](docs/getting-started/install-and-build.md) covers setup.
