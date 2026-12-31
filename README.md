# Mosaic

Mosaic is a C++23 game engine split into modules. It builds with `-fno-exceptions -fno-rtti`, renders with Vulkan (1.3 or newer, built with the 1.4 SDK), has a Null backend for servers without graphics, and compiles Slang shaders offline with `mosaic-cook`.

## Features

- **Core:** `Result<T>` errors, one `App` that owns everything and tears it down in reverse order, and `MOSAIC_ENABLE_*` options to leave modules out.
- **Rendering:** bindless Vulkan renderer with a frame graph, PBR, shadows, clustered lighting, GPU culling, SSAO, TAA and bloom. The Null backend runs on machines without a GPU.
- **Simulation:** archetype and sparse-set ECS with a parallel scheduler, Jolt physics, Recast/Detour navigation, skeletal animation with optional GPU skinning, and miniaudio spatial audio.
- **Content and mods:** the base game, DLC and mods are all `.zip` packs with a `pack.json`, patched with RFC 7396 JSON Merge Patch.
- **Editor:** a desktop editor in [`editor/`](editor/README.md) that uses only the public SDK.

## Quick Start

One command gets the tools, clones Mosaic into `Mosaic` in your home directory, and builds the SDK and the editor. The first build takes a while; run the same command again to go on after an interruption, or to update. At the end it prints the commands that build and run your first game; on Windows the editor is in the Start menu.

```powershell
# Windows 10 or 11, in PowerShell; no administrator rights needed
irm https://raw.githubusercontent.com/Ayxanb/Mosaic/main/install.ps1 | iex
```

```bash
# Ubuntu 24.04, Debian 13 or newer
curl -fsSL https://raw.githubusercontent.com/Ayxanb/Mosaic/main/install.sh | sh
```

To make a game without building the engine, download the published SDK instead, which takes minutes. In a checkout, `python scripts/setup.py --release` does that, and `--check` only says what is missing. See [Install & Build](docs/getting-started/install-and-build.md#one-command-setup).

### Build it yourself

Prerequisites: LLVM-MinGW Clang (Windows) or GCC 14 (Linux), CMake 3.25+, Ninja, Python 3, and the Vulkan 1.4 SDK for graphical builds. See [Install & Build](docs/getting-started/install-and-build.md) for the full preset table, `MOSAIC_ENABLE_*` options, and external SDK integration.

```powershell
# Windows (Vulkan + samples + tests)
cmake --preset win-mingw-debug
cmake --build --preset win-mingw-debug
ctest --preset win-mingw-debug --output-on-failure

# Run a minimal sample or the playable 3D samples
./build/win-mingw-debug/bin/mosaic_hello_3d.exe
./build/win-mingw-debug/bin/mosaic_fps_sample.exe
```

```bash
# Linux (Null RHI build + tests, no GPU required)
cmake --preset linux-gcc14-debug
cmake --build --preset linux-gcc14-debug
ctest --preset linux-gcc14-debug --output-on-failure
```

To run the fast zero-compile checks (docs, layering, header firewall, comments, and hygiene):

```powershell
python scripts/verify.py --checks-only
```

All build trees, compiled shaders, caches, and logs stay under the gitignored `build/<preset>/` directory, with executables in `build/<preset>/bin/`.

## Repository Layout

| Path | Purpose |
|---|---|
| `engine/` | Public C++23 headers (`include/mosaic/`), module sources (`src/`), Slang shaders (`assets/`), and vendored deps (`vendor/`) |
| `editor/` | Standalone desktop editor built against the public Mosaic SDK ([editor/README.md](editor/README.md)) |
| `examples/` | Playable and onboarding samples with controls ([examples/README.md](examples/README.md)) |
| `templates/` | Projects to copy: `templates/mosaic-game/` (a small 3D game) and `templates/mosaic-starter/` (headless) |
| `tools/` | Offline CLI tooling including `mosaic-cook` ([tools/README.md](tools/README.md)) |
| `tests/` | Automated unit, contract, fuzz-smoke, and SDK consumer tests |
| `cmake/` | CMake 3.25+ build modules, compiler flags, and isolated dependency wiring |
| `scripts/` | Verification, layering, firewall, packaging, and hygiene automation ([scripts/README.md](scripts/README.md)) |
| `docs/` | Guides, reference, architecture, design rules and roadmap ([docs/README.md](docs/README.md)) |
| `.github/` | CI workflows, issue/PR templates, security, support, and code of conduct |

## Documentation

The [documentation index](docs/README.md) lists everything. The main pages:

- [What Mosaic supports](docs/reference/capabilities.md): engine, editor, tool and CI features, and what is planned or out of scope
- [Install and build](docs/getting-started/install-and-build.md): toolchains, CMake presets, build options, editor and SDK setup
- [Examples](examples/README.md): the seven samples and their controls
- [Architecture](docs/ARCHITECTURE.md): modules, runtime, renderer and checks
- [Design rules](docs/MANIFESTO.md): seven rules and the terms used in the code
- [Roadmap](docs/ROADMAP.md) & [Changelog](CHANGELOG.md): plans and release history
- [Contributing](CONTRIBUTING.md): Git workflow, commits, coding standards and checks
- [Support](.github/SUPPORT.md) and [Security](.github/SECURITY.md): platforms and vulnerability reports

For automated agent and tooling rules, see [AGENTS.md](AGENTS.md).

## License

Mosaic is distributed under the terms of [LICENSE](LICENSE). Vendored and redistributed third-party notices live in [THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md).
