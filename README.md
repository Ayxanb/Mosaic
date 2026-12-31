# Mosaic

Mosaic is a modular **C++23** game engine built for predictable performance, clean module boundaries, and zero-overhead composition. It compiles with `-fno-exceptions -fno-rtti`, avoids hidden global singletons, pairs a Vulkan 1.3+ bindless renderer (built with the Vulkan 1.4 SDK) with a zero-graphics Null backend for servers, and compiles Slang shaders offline via `mosaic-cook`.

## Highlights

- **Modular C++23 Spine:** Locked to C++23 with `Result<T>` error handling, explicit single-`App` ownership, deterministic teardown, and pay-only-for-what-you-use `MOSAIC_ENABLE_*` modules.
- **Vulkan 1.4 & Headless RHI:** Single bindless descriptor model (`set = 0`), composable `FrameGraph` passes (PBR, shadows, clustered lighting, GPU culling, SSAO, TAA, bloom), plus a Null RHI backend for GPU-less servers and CI.
- **ECS & Simulation:** Hybrid Archetype/SparseSet `World`, parallel scheduler, Jolt Physics, Recast/Detour navigation & AI, headless-safe skeletal animation (with isolated GPU skinning), spatial indexing, and miniaudio spatial audio.
- **Pack #0 Content & Modding:** Virtual filesystem treating the base game, DLC, and mods identically via `.zip` packs, `pack.json`, RFC 7396 JSON patches, `.glb`/`.ktx2`/`.ogg`/`.wav` assets, and offline `mosaic-cook` tooling.
- **Companion Editor:** An in-repo desktop editor (`editor/`) built strictly against the public Mosaic SDK (see [editor/README.md](editor/README.md)).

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
| `docs/` | Documentation portal, guides, architecture, manifesto, and roadmap ([docs/README.md](docs/README.md)) |
| `.github/` | CI workflows, issue/PR templates, security, support, and code of conduct |

## Documentation

Start at the **[Documentation Portal](docs/README.md)** for role-based navigation:

- [What Mosaic Currently Supports](docs/reference/capabilities.md) — Complete verified inventory of supported engine, editor, tool, and CI features (plus planned vs. out-of-scope)
- [Getting Started](docs/getting-started/install-and-build.md) — Toolchains, all CMake presets, build options, editor setup, and SDK integration
- [Examples & Controls](examples/README.md) — All 7 samples, quick-run commands, and FPS/TPS keybindings
- [Architecture](docs/ARCHITECTURE.md) — Acyclic module DAG, runtime stack, RHI, rendering passes, and quality gates
- [Manifesto](docs/MANIFESTO.md) — The 7 design axioms and 9-word ubiquitous vocabulary
- [Roadmap](docs/ROADMAP.md) & [Changelog](CHANGELOG.md) — Direction, 1.0.0 criteria, and release history
- [Contributing](CONTRIBUTING.md) — Git workflow, Conventional Commits, coding standards, and verification
- [Support](.github/SUPPORT.md) & [Security](.github/SECURITY.md) — Supported platforms, toolchains, and vulnerability reporting

For automated agent and tooling rules, see [AGENTS.md](AGENTS.md).

## License

Mosaic is distributed under the terms of [LICENSE](LICENSE). Vendored and redistributed third-party notices live in [THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md).
