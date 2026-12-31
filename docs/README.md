# Mosaic Documentation

Read these before changing the engine:

- [Design rules](MANIFESTO.md): seven rules and the terms used in the code.
- [Architecture](ARCHITECTURE.md): module graph, language standard, runtime and checks.
- [Contributing](../CONTRIBUTING.md): Git workflow, commits, coding standards and pre-merge checks.

## Where to start

| You want to... | Start here |
|---|---|
| Evaluate the engine | [What Mosaic Currently Supports](reference/capabilities.md) → [The Mental Model](getting-started/mental-model.md) → [Install & Build](getting-started/install-and-build.md) → [FAQ & Cookbook](guides/faq-and-cookbook.md) |
| Make a 3D game | [Hello 3D](getting-started/hello-3d.md) → [Runtime & Modules](guides/runtime-and-modules.md) → [ECS & Scene](guides/ecs-and-scene.md) → [Gameplay Subsystems](guides/gameplay-subsystems.md) |
| Make a 2D game or UI | [Hello 2D](getting-started/hello-2d.md) → [ECS & Scene](guides/ecs-and-scene.md) |
| Write a server or simulation | [Hello Headless](getting-started/hello-headless.md) → [Runtime & Modules](guides/runtime-and-modules.md) |
| Work on rendering or shaders | [Rendering & Shaders](guides/rendering-and-shaders.md) → [Debugging & Profiling](guides/debugging-and-profiling.md) |
| Make mods or content | [Assets & Modding (Pack #0)](guides/assets-and-modding.md) → [mosaic-cook CLI](../tools/README.md) |
| Build tools | [Editor and Tools Integration](guides/editor-and-tools-integration.md) → [Versioning and ABI](reference/versioning-and-abi.md) |
| Contribute to the engine | [CONTRIBUTING.md](../CONTRIBUTING.md) → [CI Baselines](reference/ci-baselines.md) → [Verification Scripts](../scripts/README.md) |
| Maintain releases | [Maintenance and Releases](guides/maintenance-and-releases.md) → [Versioning and ABI](reference/versioning-and-abi.md) → [Roadmap](ROADMAP.md) |

### Getting Started
- [The Mental Model](getting-started/mental-model.md): How a program is put together, the vocabulary, coordinates and depth, error handling, and what the engine does not do.
- [Install & Build](getting-started/install-and-build.md): Toolchains, all CMake presets, and external `find_package(Mosaic CONFIG REQUIRED)` consumer setup.
- [Hello Headless](getting-started/hello-headless.md): Zero-graphics `App` + `Schedule` loop for dedicated servers and simulation tools (`examples/headless/`).
- [Hello 3D](getting-started/hello-3d.md): Minimal lit 3D application using `RuntimeHost`, `RenderContext`, `GpuScene`, `EcsRenderSync` and `Forward3DPipeline` (`examples/hello_3d/`).
- [Hello 2D](getting-started/hello-2d.md): Standalone 2D sprites, particles, and clickable UI button using `mosaic::gfx_2d` with zero 3D dependencies (`examples/hello_2d/`).

### Core & Subsystem Guides
- [Runtime & Modules](guides/runtime-and-modules.md): Ownership hierarchy, `FixedTimestepClock`, CLI flags, `ModuleDesc`, atomic rollback, `kToolchainAbiHash`, and teardown rules.
- [ECS & Scene](guides/ecs-and-scene.md): Archetype SoA vs SparseSet storage, queries, change detection, relations, `CommandBuffer`, `EcsRuntime`, prefabs, and binary world persistence (`SaveWorldToBlob`).
- [Assets & Modding (Pack #0)](guides/assets-and-modding.md): Virtual filesystem, `pack.json`, `MountPackSet`, RFC 7396 JSON Merge Patch, loaders, `AssetCache`, and packaging with `mosaic-cook`.
- [Rendering & Shaders](guides/rendering-and-shaders.md): Reverse-Z convention, bindless `set = 0` descriptor tables, composable pass order, `FrameUniforms` helpers, `ForwardDrawPush` ABI, custom pipelines, Slang shaders, hot reload, and GPU timestamp rules.
- [Gameplay Subsystems](guides/gameplay-subsystems.md): Integration recipes for Jolt Physics, miniaudio Spatial Audio, Input `ActionMap`, Skeletal Animation & GPU skinning, AI/Navigation, and Spatial Indexing.
- [Debugging & Profiling](guides/debugging-and-profiling.md): Logging, crash breadcrumbs, Tracy, frame times, GPU pass timestamps, RenderDoc, sanitizers, and troubleshooting.
- [Memory & Threading](guides/memory-and-threading.md): Allocators, the job system, and a thread-safety table.
- [FAQ & Cookbook](guides/faq-and-cookbook.md): Short answers and small recipes.
- [Editor and Tools Integration](guides/editor-and-tools-integration.md): How the in-repo Mosaic Editor (`editor/`) and external tools link the public SDK, register tool modules, render offscreen, and draw UI overlays.
- [Maintenance and Releases](guides/maintenance-and-releases.md): Dependency upgrades, the size budget and the release checklist.

### Reference
- [What Mosaic Currently Supports](reference/capabilities.md): Engine, editor, tool, sample and CI features, and what is planned or out of scope.
- [Module Catalog & Maturity Matrix](reference/module-catalog.md): Every CMake target, C++ namespace, `MOSAIC_ENABLE_*` toggle, headless safety, and maturity tier.
- [CI Baselines](reference/ci-baselines.md): Compiler settings, source gates, and what CI runs.
- [Tools (`mosaic-cook`)](../tools/README.md): Offline CLI reference.
- [Verification Scripts](../scripts/README.md): Static checks, build orchestration, and SDK verification.
- [Versioning and ABI](reference/versioning-and-abi.md): Version numbers, the ABI hash, module and pack ranges, and deprecation.
- [Examples & Controls](../examples/README.md): All 7 samples, quick-run commands, and FPS/TPS keybindings.
- [Mosaic Editor](../editor/README.md): Standalone desktop editor built against the public Mosaic SDK.

### Project
- [Roadmap](ROADMAP.md), [Changelog](../CHANGELOG.md), [Security Policy](../.github/SECURITY.md) and [Support](../.github/SUPPORT.md).

`scripts/check_docs.py` checks these files for broken links, unknown presets, missing `<mosaic/...>` headers and stale example excerpts.
