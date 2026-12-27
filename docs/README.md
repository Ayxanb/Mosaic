# Mosaic Documentation Portal

Welcome to the official documentation for **Mosaic**, a modular **C++23** game engine built with `-fno-exceptions -fno-rtti`, zero global singletons, a Vulkan 1.4 bindless RHI, a zero-graphics Null backend for headless servers, and Slang shaders compiled offline via `mosaic-cook`.

## Core Principles

Before writing code or contributing, review the repository's three anchor documents:

- **[MANIFESTO.md](MANIFESTO.md)** — The 7 design axioms and 9-word ubiquitous vocabulary.
- **[ARCHITECTURE.md](ARCHITECTURE.md)** — Acyclic module DAG, C++23 lock, runtime stack, and quality gates.
- **[CONTRIBUTING.md](../CONTRIBUTING.md)** — Git workflow, Conventional Commits, coding standards, and pre-merge checks.

## Choose Your Path

| I am a... | Start here |
|---|---|
| **Newcomer / Evaluator** | [What Mosaic Currently Supports](reference/capabilities.md) → [The Mental Model](getting-started/mental-model.md) → [Install & Build](getting-started/install-and-build.md) → [FAQ & Cookbook](guides/faq-and-cookbook.md) |
| **3D Game Developer** | [Hello 3D](getting-started/hello-3d.md) → [Runtime & Modules](guides/runtime-and-modules.md) → [ECS & Scene](guides/ecs-and-scene.md) → [Gameplay Subsystems](guides/gameplay-subsystems.md) |
| **2D / UI Developer** | [Hello 2D](getting-started/hello-2d.md) → [ECS & Scene](guides/ecs-and-scene.md) |
| **Server / Simulation Engineer** | [Hello Headless](getting-started/hello-headless.md) → [Runtime & Modules](guides/runtime-and-modules.md) |
| **Graphics / Shader Engineer** | [Rendering & Shaders](guides/rendering-and-shaders.md) → [Debugging & Profiling](guides/debugging-and-profiling.md) |
| **Modder / Content Author** | [Assets & Modding (Pack #0)](guides/assets-and-modding.md) → [mosaic-cook CLI](../tools/README.md) |
| **Tool / Editor Developer** | [Editor and Tools Integration](guides/editor-and-tools-integration.md) → [Versioning and ABI](reference/versioning-and-abi.md) |
| **Engine Contributor** | [CONTRIBUTING.md](../CONTRIBUTING.md) → [CI Baselines](reference/ci-baselines.md) → [Verification Scripts](../scripts/README.md) |
| **Maintainer** | [Maintenance and Releases](guides/maintenance-and-releases.md) → [Versioning and ABI](reference/versioning-and-abi.md) → [Roadmap](ROADMAP.md) |

## Documentation Map

```mermaid
flowchart TD
    Hub["docs/README.md"] --> GS["Getting Started"]
    Hub --> G["Guides"]
    Hub --> R["Reference"]
    Hub --> RM["ROADMAP.md"]

    GS --> GS0["getting-started/mental-model.md"]
    GS --> GS1["getting-started/install-and-build.md"]
    GS --> GS2["getting-started/hello-headless.md"]
    GS --> GS3["getting-started/hello-3d.md"]
    GS --> GS4["getting-started/hello-2d.md"]

    G --> G1["guides/runtime-and-modules.md"]
    G --> G2["guides/ecs-and-scene.md"]
    G --> G3["guides/assets-and-modding.md"]
    G --> G4["guides/rendering-and-shaders.md"]
    G --> G5["guides/gameplay-subsystems.md"]
    G --> G6["guides/debugging-and-profiling.md"]
    G --> G7["guides/memory-and-threading.md"]
    G --> G8["guides/faq-and-cookbook.md"]
    G --> G9["guides/editor-and-tools-integration.md"]
    G --> G10["guides/maintenance-and-releases.md"]

    R --> R0["reference/capabilities.md"]
    R --> R1["reference/module-catalog.md"]
    R --> R2["reference/ci-baselines.md"]
    R --> R3["../tools/README.md"]
    R --> R4["../scripts/README.md"]
    R --> R5["reference/versioning-and-abi.md"]
```

### Getting Started
- [The Mental Model](getting-started/mental-model.md) — How a program is put together, the vocabulary, coordinates and depth, error handling, and what the engine does not do.
- [Install & Build](getting-started/install-and-build.md) — Toolchains, all CMake presets, and external `find_package(Mosaic CONFIG REQUIRED)` consumer setup.
- [Hello Headless](getting-started/hello-headless.md) — Zero-graphics `App` + `Schedule` loop for dedicated servers and simulation tools (`examples/headless/`).
- [Hello 3D](getting-started/hello-3d.md) — Minimal lit 3D application using `RuntimeHost`, `RenderContext`, `GpuScene`, `EcsRenderSync` and `Forward3DPipeline` (`examples/hello_3d/`).
- [Hello 2D](getting-started/hello-2d.md) — Standalone 2D sprites, particles, and clickable UI button using `mosaic::gfx_2d` with zero 3D dependencies (`examples/hello_2d/`).

### Core & Subsystem Guides
- [Runtime & Modules](guides/runtime-and-modules.md) — Ownership hierarchy, `FixedTimestepClock`, CLI flags, `ModuleDesc`, atomic rollback, `kToolchainAbiHash`, and teardown rules.
- [ECS & Scene](guides/ecs-and-scene.md) — Archetype SoA vs SparseSet storage, queries, change detection, relations, `CommandBuffer`, `EcsRuntime`, prefabs, and binary world persistence (`WorldSerializer`).
- [Assets & Modding (Pack #0)](guides/assets-and-modding.md) — Virtual filesystem, `pack.json`, `MountPackSet`, RFC 7396 JSON Merge Patch, loaders, `AssetCache`, and packaging with `mosaic-cook`.
- [Rendering & Shaders](guides/rendering-and-shaders.md) — Reverse-Z convention, bindless `set = 0` descriptor tables, composable pass order, `FrameUniforms` helpers, `ForwardDrawPush` ABI, custom pipelines, Slang shaders, hot reload, and GPU timestamp rules.
- [Gameplay Subsystems](guides/gameplay-subsystems.md) — Integration recipes for Jolt Physics, miniaudio Spatial Audio, Input `ActionMap`, Skeletal Animation & GPU skinning, AI/Navigation, and Spatial Indexing.
- [Debugging & Profiling](guides/debugging-and-profiling.md) — Logging, crash breadcrumbs, Tracy, `FrameStats`, GPU pass timestamps, RenderDoc, sanitizers, and troubleshooting.
- [Memory & Threading](guides/memory-and-threading.md) — Allocators, the job system, and a thread-safety table.
- [FAQ & Cookbook](guides/faq-and-cookbook.md) — Short answers and small recipes.
- [Editor and Tools Integration](guides/editor-and-tools-integration.md) — How the in-repo Mosaic Editor (`editor/`) and external tools link the public SDK, register tool modules, render offscreen, and draw UI overlays.
- [Maintenance and Releases](guides/maintenance-and-releases.md) — Dependency upgrades, the size budget and the release checklist.

### Reference
- [What Mosaic Currently Supports](reference/capabilities.md) — Exhaustive, codebase-verified inventory of all supported engine, editor, tool, sample, and CI capabilities (plus planned vs. out-of-scope).
- [Module Catalog & Maturity Matrix](reference/module-catalog.md) — Every CMake target, C++ namespace, `MOSAIC_ENABLE_*` toggle, DAG rank, headless safety, and honest maturity tier.
- [CI Baselines](reference/ci-baselines.md) — Compiler settings, source gates, and what CI runs.
- [Tools (`mosaic-cook`)](../tools/README.md) — Complete offline CLI reference.
- [Verification Scripts](../scripts/README.md) — Static checks, build orchestration, and SDK verification.
- [Versioning and ABI](reference/versioning-and-abi.md) — Version numbers, the ABI hash, module and pack ranges, and deprecation.
- [Examples & Controls](../examples/README.md) — All 7 samples, quick-run commands, and FPS/TPS keybindings.
- [Mosaic Editor](../editor/README.md) — Standalone desktop editor built against the public Mosaic SDK.

### Project
- [Roadmap](ROADMAP.md), [Changelog](../CHANGELOG.md), [Security Policy](../.github/SECURITY.md) and [Support](../.github/SUPPORT.md).

> **Anti-rot guarantee:** Every Markdown file in this portal is automatically audited by `scripts/check_docs.py` for broken links, stale language-standard claims, valid CMake preset names, excerpts that no longer match `examples/`, and **existence of every `#include <mosaic/...>` inside fenced C++ code blocks**.
