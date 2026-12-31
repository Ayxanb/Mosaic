# Mosaic Architecture

Authoritative architectural reference for Mosaic's acyclic module DAG, runtime stack, Vulkan 1.4 bindless RHI, composable rendering passes, asset pipeline, simulation subsystems, and automated verification gates. Every structural decision obeys [MANIFESTO.md](MANIFESTO.md). For an API-first 3D walkthrough, see [getting-started/hello-3d.md](getting-started/hello-3d.md); for the full module maturity matrix, see [reference/module-catalog.md](reference/module-catalog.md).

## 1. Standard Lock & Core Invariants

- **Identity:** `mosaic::` C++ namespace, `MOSAIC_` CMake option/macro prefix, `mosaic::` imported CMake targets (`find_package(Mosaic CONFIG REQUIRED)`).
- **Language Standard:** Locked **C++23** (`cxx_std_23`) across all targets and presets. **Explicitly NOT C++26**—experimental C++26 flags, headers, and compiler extensions are forbidden.
- **No Exceptions / No RTTI:** All first-party targets compile with `-fno-exceptions -fno-rtti` (`/EHs-c- /GR-` on MSVC) and `MOSAIC_NO_EXCEPTIONS=1`, `MOSAIC_NO_RTTI=1`. Recoverable failures return `Result<T>` / `VoidResult` (`std::expected`); programmer contract violations use `MOSAIC_ASSERT` / `MOSAIC_VERIFY`.
- **Explicit Single-Process Ownership & Deterministic Teardown:** Every `App`, `World`, `Assets`, and `RhiDevice` has explicit ownership, explicit initialization, and deterministic reverse-order teardown within a single active `App` per process (matching [MANIFESTO.md](MANIFESTO.md) Axiom #3). No hidden lazy singletons or ad-hoc service locators; process-wide infrastructure is owned and torn down by the `App` / `RuntimeHost` lifecycle rather than assuming multi-`App` coexistence in one process.
- **Public Header Firewall:** Public headers under `engine/include/mosaic/` are standalone-compilable and never leak third-party or OS headers (e.g., `vulkan/`, `SDL3/`, `Jolt/`, `slang.h`, `miniaudio.h`, `nlohmann/json.hpp`, `<windows.h>`, `<iostream>`, `<regex>`, `<filesystem>`, `<typeindex>`; full list in `scripts/check_header_firewall.py`).

## 2. Repository & Module Catalog

```text
mosaic/
├── engine/
│   ├── include/mosaic/    # Public installed C++23 SDK headers (vendor-free)
│   ├── src/              # Per-module private implementations & CMakeLists.txt
│   ├── assets/           # Built-in Slang shaders (shaders_slang/) & defaults
│   └── vendor/           # Isolated third-party deps (SYSTEM includes, zero public leakage)
├── editor/               # Standalone desktop editor built against the public Mosaic SDK
├── examples/             # hello_2d, hello_3d, headless, dedicated_server, vulkan_sandbox, fps_sample, tps_sample
├── templates/            # Projects to copy: mosaic-game (3D), mosaic-starter (headless)
├── tools/                # Offline CLI tools (mosaic-cook Slang shader compiler)
├── tests/                # Automated C++ unit, contract, and integration suite (mosaic_tests)
├── cmake/                # Toolchain flags, options, presets, and quality gate modules
├── scripts/              # Verification, layering, firewall, comment, and hygiene scripts
├── docs/                 # Portal, tutorials, guides, reference, architecture, manifesto, roadmap
├── .github/              # CI workflows, issue/PR templates, security, support, code of conduct
└── build/                # Gitignored build trees, compiled shaders, caches, and logs
```

### Acyclic Dependency DAG

[`engine/modules.json`](../engine/modules.json) lists every module with the modules it requires. A module may use what it requires, and what those require in turn, and nothing else. CMake takes the `MOSAIC_ENABLE_*` options, the build order and the SDK's package dependencies from this table and refuses to link anything it does not allow. `scripts/check_layering.py` holds every include, and the diagram below, to it. Only the modules marked as graphics (`rhi`, `gfx`, `gfx_2d`, `gfx_3d`, `anim_gfx`, `standalone`) may require graphics.

```mermaid
flowchart TD
    standalone --> gfx_2d & gfx_3d & scene
    anim_gfx --> gfx_3d & animation
    anim_physics --> physics & animation
    gfx_3d --> gfx & serialize & spatial
    gfx_2d --> gfx & ui
    gfx --> rhi & assets
    rhi --> platform
    ai --> serialize & spatial
    animation --> serialize & assets
    audio --> serialize & assets
    physics --> serialize & assets
    ui --> serialize
    scene --> serialize
    serialize --> ecs & modules
    ecs --> app
    input --> modules
    stats --> base
    assets --> modules
    modules --> app
    app --> core
    core --> platform & math
    platform --> base
    spatial --> math
    math --> base
```

- **Pay-Only-For-What-You-Use:** Optional modules are gated by explicit `MOSAIC_ENABLE_*` CMake options (`ECS`—which also gates `serialize`—`SCENE`, `RHI`, `GFX`, `GFX_2D`, `GFX_3D`, `UI`, `PHYSICS`, `AUDIO`, `ANIMATION`, `ANIM_GFX`, `ANIM_PHYSICS`, `STANDALONE`, `AI`, `INPUT`, `STATS`). A build with `MOSAIC_ENABLE_GFX=OFF`, such as the headless presets, links zero Vulkan, SDL, or audio symbols, which `scripts/check_binary.py` verifies. In a graphical build every program that uses `RuntimeHost` links SDL3, even one that opens no window.
- **Graphics Targets vs Namespaces:** namespaces and include directories match CMake targets. `mosaic::gfx` (`mosaic/gfx/`) holds FrameGraph scheduling and shared context/HUD/font-atlas/text/upload primitives, `mosaic::gfx_3d` (`mosaic/gfx_3d/`) holds the 3D PBR/shadow/cull/world/post-process passes and `Forward3DPipeline`, `mosaic::gfx_2d` (`mosaic/gfx_2d/`) holds the 2D runtime, and `mosaic::ui` (`mosaic/ui/`) holds headless-safe unstyled 2-pass layout, Pack #0 + RFC 7396 `UIStyleSheet`, focus, and retained controls; core ECS components stay in `mosaic::ecs`.
- **Linkage:** `MOSAIC_LINK_MODE` is `STATIC` (default) or `SHARED`, one DLL or shared object per compiled module. A public declaration carries the `MOSAIC_<MODULE>_API` of the library that implements it (`mosaic/base/export.hpp`), not of the directory its header is in, and inline definitions carry none. `SHARED` builds with hidden visibility, so anything used across libraries must be marked, and process-wide state (ids, registries, counters) is defined in one `.cpp`. `mosaic::base` is the compiled bottom library (logging, checks, `platform::console`) that `platform` and `core` both link.
- **Bridge Isolation:** `mosaic::animation` remains purely mathematical and headless-safe; GPU compute skinning lives exclusively in `mosaic::anim_gfx`, and what needs the physics scene, the ground for foot placement and ragdolls, in the headless `mosaic::anim_physics`.

## 3. Production Runtime Stack: `RuntimeHost`, `App`, `EcsRuntime` & `Modules`

Real graphical and headless games compose around one explicit ownership hierarchy:

```text
RuntimeHost  ──►  App (MainSchedule, typed services, mosaic::jobsystem lifecycle)
  ├── Window / Platform events + FixedTimestepClock (on_fixed_update / on_update / on_render)
  ├── EcsRuntime (World, SystemScheduler, ResourceContext, CommandBuffer)
  ├── Assets (Pack #0 VFS + layered .zip / directory mounts)
  └── RhiDevice + RenderContext + GpuScene + EcsRenderSync (graphical builds only)
```

- **`RuntimeHost` (`mosaic/app/runtime_host.hpp`):** Owns the OS window (or headless session), CLI flag parsing, `FixedTimestepClock` accumulator (spiral-of-death clamping, substep cap, interpolation `alpha`), and lifecycle callbacks (`on_init`, `on_fixed_update`, `on_update`, `on_render`, `on_event`, `on_resize`, `on_shutdown`).
- **`App` & `Schedule` (`mosaic/app/app.hpp`):** Explicit RAII root owning `MainSchedule`, `mosaic::jobsystem` worker lifecycle, and typed service storage (`EmplaceResource<T>` / `Provide<T>` / `Query<T>`). Optional strict floating-point contraction (`MOSAIC_DETERMINISTIC_FP=ON` -> `-ffp-contract=off` / `/fp:strict`) supports deterministic simulation.
- **`EcsRuntime` (`mosaic/ecs/ecs_runtime.hpp`):** Bridges `App::MainSchedule()` to the Hybrid Archetype SoA + SparseSet `ecs::World`, parallel `SystemScheduler` phases, `ResourceContext`, and deferred `CommandBuffer`.
- **`ModuleDesc` & Atomic Activation:** Each engine or game module exports a `ModuleDesc` (`id`, semantic `version`, `host_api`, `abi_hash` defaulting to `kToolchainAbiHash`, `deps`, `conflicts`, `load_order`, and `activate` / `deactivate` hooks). `ResolveModuleGraph()` validates uniqueness, ABI compatibility, and acyclicity. If module $k$ fails during `Activate`, `ModuleManager` immediately invokes `deactivate` in strict reverse order ($k-1 \dots 0$).
- **Pure C++23 Extension Model:** Native modules are version-locked C++23 SDK consumers; data and balance overrides use `.zip` packs with `pack.json` and RFC 7396 JSON Merge Patch—no embedded scripting VMs.

## 4. RHI & Bindless `set = 0` Descriptor Model

`mosaic::rhi` exposes a single handle-based `RhiDevice` and `CommandEncoder` abstraction over two backends:
- **Vulkan 1.3/1.4** (`MOSAIC_RHI_BACKEND=vulkan`, dynamically loaded via `volk` + `VK_NO_PROTOTYPES` by default on Windows) using Dynamic Rendering, Synchronization2, timeline semaphores, persistent `VkPipelineCache`, VMA memory allocation, and deferred frame-in-flight resource retirement.
- **Null Backend** (`MOSAIC_RHI_BACKEND=null`) for headless servers, deterministic unit tests, and GPU-less CI lanes.

All built-in graphics and compute shaders share one global bindless descriptor set (`set = 0`) across five typed tables (`SampledImage`, `StorageImage`, `StorageBuffer`, `UniformBuffer`, `Sampler`) with **slot `0` reserved as the invalid sentinel** and **zero `PhysicalStorageBuffer` pointers** in engine shaders.

- **Texture views.** `CreateTextureView` returns a `TextureViewHandle` with its own sampled and/or storage slot for a mip and layer range of a texture. Destroying the texture destroys its views; slots and memory are recycled only after the GPU work that could reach them has finished.
- **Transient memory.** `CreateTransientHeap` plus `CreatePlacedTexture` let textures share device-local memory. The caller records the aliasing barriers (a `MemoryBarrier`, then a transition from `Undefined`).
- **Attachments and transfers.** Depth and stencil have separate load/store operations, `DeviceCaps` reports `MIN` / `MAX` depth resolve support, and `CommandEncoder::FillBuffer` clears buffers without a source buffer.
- **Misuse and faults.** The Null backend validates every operation, whether or not `DeviceDesc::validation` is set. On device loss the Vulkan backend logs `VK_EXT_device_fault` details where the extension exists.

### When GPU memory is really freed

```mermaid
sequenceDiagram
    participant App
    participant Device as RhiDevice
    participant GPU
    App->>Device: Destroy(handle)
    Device-->>App: Handle is invalid from now on
    Device->>Device: Stamp with last submitted value per queue
    GPU-->>Device: Finished value moves forward
    App->>Device: CollectGarbage, or next allocation
    Device->>Device: Free memory and reuse the bindless slot
```

## 5. Composable Rendering (`mosaic::gfx`, `mosaic::gfx_3d`)

Graphical applications compose their own pipeline through `RenderContext` + `FrameGraph` (`mosaic::gfx`) and independent opt-in passes (`mosaic::gfx_3d`):

- **`RenderContext`, `FrameBuilder`, `TargetPool` & `FrameGraphSink` (`mosaic/gfx/render_context.hpp`, `mosaic/gfx/frame_graph_sink.hpp`):** Minimal per-frame RHI + `FrameGraph` orchestrator owning only swapchain lifecycle, viewport-sized `TargetPool` allocation, `FrameGraphSink` barrier translation and per-pass debug labels, 2-frame-in-flight fences, and GPU pass timings (zero hardcoded passes or shaders).
- **`GpuScene` (`mosaic/gfx_3d/gpu_scene.hpp`):** Manages bindless vertex-pulled mesh/material registries (including custom packed formats via `GpuVertexStreamDesc`), deduplicated GPU instancing (`g_instances`), non-blocking staging updates (`UploadMeshDeviceLocal`, `UpdateMeshVertices`, `UpdateMeshDynamic`), explicit mesh reclamation (`DestroyMesh`), and externally owned GPU buffers (`RegisterExternalMesh`, e.g., compute-skinned characters).
- **Opt-In Building-Block Passes:** `CascadeShadowPass`, `ClusteredLightingPass`, `GpuCullPass`, `DepthVelocityPass`, `HzbPyramidPass`, `ForwardPbrPass`, `SkyDomePass`, `SsaoPass`, `WaterSurfacePass` (with planar reflection via `SV_ClipDistance`), `DecalPass`, `OutlinePass`, `Particle3DPass`, `HdrPostProcessPass`, `DebugDraw`, `HudRenderer` (with paged Unicode `FontAtlas` + `FontAtlasFlush` pre-pass and `mosaic::gfx::text`), `gfx_2d::Renderer2DPass`, and `anim_gfx::GpuSkinningPass` share one contract: `Create(device, assets, desc)`, move-only ownership with `Destroy()` / `IsValid()`, and a single `AddToGraph(FrameBuilder &, input)` that sizes internal targets from the frame. Per-frame rings protect their slots through `FrameBuilder::OnSubmitted`.
- **`Forward3DPipeline` (`mosaic/gfx_3d/forward_3d_pipeline.hpp`):** Opt-in composer over opaque/transparent 3D passes, lazy `SceneSnapshot`, frame uniforms, and TAA/occlusion history. Disabled features create no GPU resources.
- **`EcsRenderSync` (`mosaic/gfx_3d/ecs_render_sync.hpp`):** Stateless bridge syncing `RenderMeshRefComponent`, `LightComponent`, and the highest-priority active `CameraComponent` into `GpuScene` and `EcsFrameInputs` in a single `SyncFrame()` call.

## 6. Asset Pipeline, Serialization & Pack #0 Modding

Mosaic treats the base game as **Pack #0**—every content source (base game, expansion, or mod) mounts through one virtual filesystem (`mosaic::Assets`):

- **`Assets`, `ZipPack` & `MountPackSet`:** Mounts `.zip` archives and loose development directories behind a canonical, case-sensitive POSIX VFS with symlink/traversal containment. `Assets::MountPackSet` resolves pack manifests (`pack.json`), dependency graphs, conflict checks, and load order in one step; JSON files compose top-down via RFC 7396 JSON Merge Patch (`$append`, `$prepend`, `$remove`, `$mixins`).
- **Loaders & `AssetCache`:** `LoadMesh` imports rigid and skeletal PBR assets (`.glb`, `.gltf`, `.fbx`, `.obj`, plus standalone Mixamo clips); the functions in `texture_loader.hpp` decode RGBA8 images and hardware-compressed GPU textures including **`.ktx2`** (alongside DDS/BCn) with mip chains; `AssetCache<Tag, T>` provides thread-safe generational caching without holding locks during decode I/O.
- **Scene & Binary Persistence (`mosaic::serialize`, `mosaic::scene`):** one app-owned `serialize::TypeRegistry` drives JSON scenes, prefabs and schema migration; reflection-driven **`serialize::SaveWorldToBlob` / `LoadWorldFromBlob`** (`MOSAIC_REFLECT_BEGIN` / `MOSAIC_REFLECT_FIELD`) are the single versioned, FNV-1a-verified binary world save/load path.

## 7. Simulation Subsystems: Physics, Animation, AI, Spatial & Audio

- **Physics (`mosaic::physics`):** Jolt Physics sharing the `App` Chase-Lev job pool (rigid bodies, `CharacterControllerComponent`, mesh colliders, raycasts, trigger sensors) with zero graphics dependencies.
- **Animation (`mosaic::animation`, `mosaic::anim_gfx`, `mosaic::anim_physics`):** Headless-safe skeletal pose evaluation, blend graphs, locomotion, IK, foot placement, and montages; GPU compute skinning (`GpuSkinningPass`) isolated in `mosaic::anim_gfx`; ragdolls and the ground for foot placement in `mosaic::anim_physics`.
- **AI & Navigation (`mosaic::ai`):** Recast/Detour `TiledNavMesh` with dynamic obstacles and off-mesh links, crowd avoidance, perception, and behavior trees with utility selection.
- **Spatial Indexing (`mosaic::spatial`):** Header-only `DynamicBvh` and `SpatialHash3D` sharing one query grammar (`QueryAabb`, `QuerySphere`, `QueryFrustum`, `QueryRay`, `QueryRayClosest`, `QueryNearest`, `Bounds`, `Count`; see `spatial/query.hpp`). The hash adds layer masks and per-worker `SpatialQueryScratch`.
- **Spatial Audio (`mosaic::audio`):** miniaudio-backed bus mixer and 3D spatialized sound playback (`.ogg`, `.wav`) decoupled from rendering.

## 8. Verification & Quality Gates

All changes are gated by `scripts/verify.py` and tracked in [reference/ci-baselines.md](reference/ci-baselines.md):

| Gate | Command | Enforced Invariant |
|---|---|---|
| Acyclic Module DAG | `python scripts/check_layering.py --strict all` | Zero undeclared edges, zero legacy `<engine/...>` includes |
| Public Header Firewall | `python scripts/check_header_firewall.py` | Zero vendor/OS header leaks across public `mosaic/` headers under `-fno-exceptions -fno-rtti` |
| Comment Standard | `python scripts/check_comments.py` | No AI/assistant names, session/workstream tags, or untracked `TODO`s in C++ and `.slang` comments |
| Documentation Integrity | `python scripts/check_docs.py` | Scans maintained Markdown: zero broken links, C++23 lock, `docs/ARCHITECTURE.md < 400` lines, valid `#include <mosaic/...>` headers, valid presets, marked excerpts match `examples/` |
| Tree Hygiene & SLOC Ceiling | `python scripts/check_tree_hygiene.py` | No stray files, orphaned shaders, or unregistered sources; first-party engine within the line limit in [AGENTS.md](../AGENTS.md) |
| Build & Test Matrix | `python scripts/verify.py --preset <preset>` | Warnings-as-errors build and `mosaic_tests` for the chosen preset; [CI baselines](reference/ci-baselines.md) lists what CI runs |
