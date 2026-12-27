# Mosaic

Mosaic is a modular **C++23** game engine built for predictable performance, strict ABI hygiene, and cross-vendor GPU portability. It compiles cleanly under `-fno-exceptions -fno-rtti` with zero global singletons, pairs a Vulkan 1.4 bindless RHI with a zero-graphics Null backend for headless servers, and uses Slang shaders compiled offline via `mosaic-cook`.

## Core Capabilities

- **Language & Runtime:** Locked **C++23** (`mosaic::` namespace, `MOSAIC_` prefix), `-fno-exceptions -fno-rtti`, `Result<T>` / `VoidResult` error handling, `RuntimeHost` windowed/headless session loop, explicit single-`App` ownership per process with deterministic reverse-order teardown, `Schedule` stages, and a work-stealing Chase-Lev job pool.
- **ECS & Scene:** Hybrid Archetype SoA + SparseSet `World`, `EcsRuntime` parallel scheduler, entity relations, change detection, typed resources, data-driven JSON scenes/prefabs, and reflection-driven binary `WorldSerializer` persistence.
- **Vulkan 1.4 Bindless RHI & Composable `RenderContext` + `FrameGraph`:** Single-set (`set = 0`) bindless descriptor model with zero `PhysicalStorageBuffer` pointers in engine shaders (`bufferDeviceAddress` is enabled for opt-in `RhiDevice::GetBufferDeviceAddress` use), `RenderContext` + `FrameBuilder` + `TargetPool`, Reverse-Z depth, opt-in `CascadeShadowPass`, `ClusteredLightingPass` (`16x9x24`), `GpuCullPass`, `DepthVelocityPass`, `HzbPyramidPass`, `ForwardPbrPass`, `SkyDomePass`, `SsaoPass`, `HdrPostProcessPass` (TAA, dual-pass mip bloom, ACES/AgX), `DebugDraw`, `HudRenderer`, GPU timestamp profiling, runtime `ShaderHotReloader` and frame capture.
- **Slang Shader Pipeline:** Offline compilation from `.slang` to SPIR-V (`.spv`) plus reflection metadata (`.spv.json`) via `mosaic-cook`.
- **Physics, Animation, AI, Spatial & Audio:** Jolt Physics (`mosaic::physics`) sharing the `App` job pool, glTF skeletal/PBR mesh loading via cgltf (Assimp importers for `.fbx`/`.obj` in development builds), headless-safe skeletal animation (`mosaic::animation`) with isolated GPU skinning (`mosaic::anim_gfx`), Recast/Detour tiled navmesh, crowd avoidance, perception, and behavior trees (`mosaic::ai`), `SpatialHash3D` with `QueryNearest` (`mosaic::spatial`), and miniaudio spatial/bus mixing (`mosaic::audio`).
- **Layered Content & Assets:** Pack #0 virtual filesystem (`Assets`, `MountPackSet`, `ZipPack`, `pack.json`, RFC 7396 `Patch` overrides, canonical path containment), `TextureLoader` (RGBA8, BCn/DDS, `.ktx2`), and thread-safe generational `AssetCache`.

## Repository Layout

| Directory | Purpose |
|---|---|
| `engine/` | Public installed C++23 headers (`include/mosaic/`), module implementations (`src/`), built-in Slang shaders (`assets/shaders_slang/`), and isolated third-party dependencies (`vendor/`) |
| `examples/` | Playable & onboarding samples: `hello_3d`, `hello_2d`, `headless`, `dedicated_server`, `vulkan_sandbox`, `fps_sample`, and `tps_sample` |
| `templates/` | Starter project template (`templates/mosaic-starter/`) for external SDK consumers |
| `tools/` | Offline CLI tools including the Slang shader compiler `mosaic-cook` ([tools/README.md](tools/README.md)) |
| `tests/` | Automated C++ unit, contract, and integration test suite (`mosaic_tests`) |
| `cmake/` | CMake 3.25+ build modules, compiler/warning flags, presets support, and dependency wiring |
| `scripts/` | Verification, layering, header firewall, comment style, and hygiene automation ([scripts/README.md](scripts/README.md)) |
| `docs/` | Tutorials, guides, and reference ([docs/README.md](docs/README.md)) |

All generated build trees, compiled shaders, caches, and logs live exclusively under the gitignored `build/<preset>` directory, with compiled executables placed in `build/<preset>/bin/`.

## Quick Start

On a new Windows PC, run `setup.bat`. It installs any missing tools with `winget`, sets `PATH` and `VULKAN_SDK`, and builds `win-mingw-debug`.

Prerequisites: LLVM-MinGW Clang (Windows) or GCC 14 (Linux), Ninja, CMake 3.25+, Python 3, and the Vulkan 1.4 SDK headers for graphical Vulkan presets. See [Install & Build](docs/getting-started/install-and-build.md) for the platform and GPU support table.

```powershell
# Configure and build the Windows LLVM-MinGW debug preset (Vulkan + samples + tests)
cmake --preset win-mingw-debug
cmake --build --preset win-mingw-debug

# Run the automated test suite
ctest --preset win-mingw-debug --output-on-failure
# Or invoke the test binary directly:
./build/win-mingw-debug/bin/mosaic_tests.exe

# Run minimal onboarding samples
./build/win-mingw-debug/bin/mosaic_hello_3d.exe
./build/win-mingw-debug/bin/mosaic_hello_2d.exe

# Run the playable 3D samples
./build/win-mingw-debug/bin/mosaic_vulkan_sandbox.exe
./build/win-mingw-debug/bin/mosaic_fps_sample.exe
./build/win-mingw-debug/bin/mosaic_tps_sample.exe
```

On Linux (Null RHI build + tests, no GPU needed):

```bash
cmake --preset linux-gcc14-debug
cmake --build --preset linux-gcc14-debug
ctest --preset linux-gcc14-debug --output-on-failure
./build/linux-gcc14-debug/bin/mosaic_tests
```

### Verification & Presets

```powershell
# Fast zero-compile checks (layering, header firewall, comments, docs, hygiene)
python scripts/verify.py --checks-only

# Full Windows graphical build + verification
python scripts/verify.py --preset win-mingw-debug

# Zero-graphics headless build + tests (no Vulkan SDK required)
python scripts/verify.py --preset win-mingw-headless
```

| Preset | Platform | Build Type | RHI Backend | Intended Use |
|---|---|---|---|---|
| `win-mingw-debug` | Windows | Debug | Vulkan | Primary development, DWARF symbols, samples, `mosaic_tests` |
| `win-mingw-profile` | Windows | RelWithDebInfo | Vulkan | Optimized profiling with CodeView + PDB |
| `win-mingw-shipping` | Windows | Release | Vulkan | Static ThinLTO release binary |
| `win-mingw-shared-debug` | Windows | Debug | Vulkan | `MOSAIC_LINK_MODE=SHARED`: engine modules as DLLs beside the executables |
| `win-mingw-null-debug` | Windows | Debug | Null | Render pass tests that need no GPU |
| `win-mingw-headless` | Windows | Debug | Null | Zero-graphics dedicated server and CI verification |
| `linux-gcc14-debug` | Linux | Debug | Null | Linux GCC 14 verification under `-fno-exceptions -fno-rtti` |
| `linux-gcc14-headless` | Linux | Debug | Null | Zero-graphics dedicated server verification; needs no SDL3, X11, or Wayland |
| `linux-gcc14-shared-debug` | Linux | Debug | Null | `MOSAIC_LINK_MODE=SHARED`: engine modules as shared objects |
| `linux-vulkan-debug` | Linux | Debug | Vulkan | Linux GCC 14 Vulkan graphical build + tests |
| `linux-vulkan-shared-debug` | Linux | Debug | Vulkan | `MOSAIC_LINK_MODE=SHARED`: Linux Vulkan engine shared objects (for editor/hot-reload) |
| `linux-vulkan-shipping` | Linux | Release | Vulkan | Optimized static Linux Vulkan release binary (`MOSAIC_BUILD_TESTS=OFF`) |
| `linux-clang-asan-ubsan` | Linux | RelWithDebInfo | Null | AddressSanitizer + LeakSanitizer + UBSan verification |
| `linux-clang-tsan` | Linux | RelWithDebInfo | Null | Isolated ThreadSanitizer verification |
| `win-msvc-debug` | Windows | Debug | Vulkan | Secondary MSVC 19.40+ CI lane |

## Sample Controls

Both `mosaic_fps_sample` and `mosaic_tps_sample` share unified movement and live rendering toggles:

| Input | `mosaic_fps_sample` | `mosaic_tps_sample` |
|---|---|---|
| `W` / `A` / `S` / `D` | Move character | Move character |
| `Mouse` / `Scroll` | Look | Orbit camera / zoom distance |
| `Shift` / `Space` / `C` | Sprint / Jump / Crouch | Sprint / Jump / Crouch |
| `LMB` / `RMB` | Primary fire / Physics projectile | Primary fire / Physics projectile |
| `R` | Reset arena state | Reset arena state |
| `F1` | Debug draw | Debug draw |
| `F2` / `F3` / `F4` | Bloom / Clustered lights / SSAO | Bloom / Clustered lights / SSAO |
| `F5` / `F6` | GPU culling / Shadows | GPU culling / Image-based lighting |
| `F7` or `O` | — | Sun orbit |
| `F8` | Tessellation (when supported) | Lighting preset (also `L`) |
| `F9` | Anti-aliasing mode | Anti-aliasing mode (also `T`) |
| `F10` | Sharpen strength | — |
| `F11` or `V` | — | Tessellation |
| `M` | Parallax mapping | Parallax mapping (also `F12`) |
| `[` / `]`, `H`, `P` | — | Sharpen less / more, HUD, next viewpoint |
| `Esc` | Unlock cursor (press again to exit) | Unlock cursor (press again to exit) |

## Documentation

Start at the **[Documentation Portal (`docs/README.md`)](docs/README.md)** for role-based navigation across newcomers, game developers, graphics/shader engineers, modders, and contributors:

- [docs/getting-started/mental-model.md](docs/getting-started/mental-model.md) — Five-minute overview: program shape, vocabulary, coordinates, errors, and limits
- [docs/getting-started/install-and-build.md](docs/getting-started/install-and-build.md) — Toolchains, presets, and external `find_package(Mosaic CONFIG REQUIRED)` consumer setup
- [docs/getting-started/hello-3d.md](docs/getting-started/hello-3d.md) — 3D quickstart (`examples/hello_3d/`)
- [docs/getting-started/hello-2d.md](docs/getting-started/hello-2d.md) — Standalone 2D sprites & UI quickstart (`examples/hello_2d/`)
- [docs/getting-started/hello-headless.md](docs/getting-started/hello-headless.md) — Zero-graphics `App` + `Schedule` server quickstart (`examples/headless/`)
- [docs/guides/rendering-and-shaders.md](docs/guides/rendering-and-shaders.md) — Reverse-Z, bindless `set = 0` ABI, composable pass order, `FrameUniforms`, and Slang shaders
- [docs/guides/faq-and-cookbook.md](docs/guides/faq-and-cookbook.md) — Short answers and small recipes
- [docs/reference/module-catalog.md](docs/reference/module-catalog.md) — CMake targets, namespaces, feature toggles, and honest maturity tiers
- [docs/reference/ci-baselines.md](docs/reference/ci-baselines.md) — Compiler settings, source gates, and what CI runs
- [ARCHITECTURE.md](ARCHITECTURE.md) — Acyclic module DAG and core invariants
- [MANIFESTO.md](MANIFESTO.md) — Core design axioms and ubiquitous vocabulary
- [CONTRIBUTING.md](CONTRIBUTING.md) — Git workflow, Conventional Commits, coding standards, and pre-merge checks
- [tools/README.md](tools/README.md) — Complete `mosaic-cook` offline CLI reference
- [docs/guides/editor-and-tools-integration.md](docs/guides/editor-and-tools-integration.md): using the SDK from an external tool
- [docs/guides/maintenance-and-releases.md](docs/guides/maintenance-and-releases.md): dependency upgrades and releases
- [docs/reference/versioning-and-abi.md](docs/reference/versioning-and-abi.md): versions, ABI and deprecation
- [docs/ROADMAP.md](docs/ROADMAP.md): direction and 1.0.0 criteria
- [CHANGELOG.md](CHANGELOG.md): changes by release
- [SECURITY.md](SECURITY.md): reporting and the threat model
- [SUPPORT.md](SUPPORT.md): supported toolchains and platforms
- [AGENTS.md](AGENTS.md) — Workspace rules for automated tooling
- [THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md) — Vendored third-party license notices
