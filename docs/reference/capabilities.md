# What Mosaic Currently Supports

Complete, codebase-verified inventory of everything currently implemented in **Mosaic** (`0.2.0`), followed by a clear split between **planned future capabilities** and **design non-goals**.

For module-level targets and headers, see [Module Catalog](module-catalog.md). For architectural invariants, see [Architecture](../ARCHITECTURE.md) and [Manifesto](../MANIFESTO.md).

## 1. Core Spine, Runtime & Tooling Foundation

- **C++23 Standard & Error Model (`mosaic::base`, `mosaic::math`):**
  - Strictly C++23 (`-fno-exceptions -fno-rtti` / `/EHs-c- /GR-`), `Result<T>` / `VoidResult` (`std::expected`), `MOSAIC_TRY` / `MOSAIC_TRY_ASSIGN`, `MOSAIC_ASSERT` / `MOSAIC_CHECK` / `MOSAIC_VERIFY`.
  - Compile-time reflection (`MOSAIC_REFLECT_BEGIN`, `MOSAIC_REFLECT_FIELD`, `MOSAIC_REFLECT_FIELD_AS`, `MOSAIC_REFLECT_FIELD_META`, `MOSAIC_REFLECT_COMPONENT`, `MOSAIC_REFLECT_ENUM`).
  - PIMPL-firewalled dynamic JSON (`mosaic::JsonValue`, `mosaic::JsonView`) and reflection-driven JSON (`mosaic::core::SaveJson` / `LoadJson`).
  - Generated version headers (`<mosaic/base/version.hpp>`), `MOSAIC_<MODULE>_API` export macros (`STATIC` and `SHARED` builds), `InplaceFunction<Sig, N>`, GLM math wrapper (`Reverse-Z`, radians, `wxyz` quaternions, `AABB`).
- **Platform Layer (`mosaic::platform`):**
  - Cross-platform filesystem (`UserDataDir`, `WriteFileAtomic`, `ShowInFileManager`), directory file watcher (`MOSAIC_ENABLE_FILE_WATCHER`), subprocess execution (`platform::Process`, `platform::LaunchDetached`), dynamic library loading, virtual memory (`platform::vm`), thread naming/priority/affinity (`platform::SetCurrentThreadName` / `Priority` / `Affinity`).
  - SDL3 windowing, multi-window support, borderless hit-testing (`window::SetHitTestCallback`), Windows Mica/Acrylic backdrop (`window::SetBackdropEffect`), DPI content scale (`window::GetContentScale`), IME text input area, clipboard, cursor lock/shapes, and zero-graphics headless stub (`MOSAIC_ENABLE_GFX=OFF`).
- **Memory, Threading & Diagnostics (`mosaic::core`, `mosaic::stats`):**
  - Allocators: `TaggedHeapAllocator` (per-`AllocTag` tracking + `ScopedNoAllocGuard`), double-buffered `FrameAllocator` (2×4 MiB), per-worker `WorkerFrameArena` (2×256 KiB, up to 64 workers), `FrameScratch<T>`, `core::VmLinearArena` (single-threaded `Alloc` and lock-free `AllocConcurrent`).
  - Work-stealing Chase-Lev `mosaic::jobsystem` (`High` / `Normal` / `Background` priorities, `ParallelFor`, `ParallelForRange`, `Counter`, `SubmitMainThread` / `DrainMainThread`, deterministic `--mosaic-serial` mode).
  - Asynchronous categorized logging (`<mosaic/base/logging.hpp>`) with file rotation (`.1`–`.3`), custom sinks, `--log=<spec>` runtime filtering, `MOSAIC_LOG_ONCE` / `MOSAIC_LOG_EVERY_SEC`, and lock-free 64-line crash breadcrumb ring.
  - Crash reporting (`<mosaic/core/crash_reporter.hpp>`): Windows minidumps and POSIX async-signal-safe crash logs with backtraces (`InstallThreadStack`).
  - Typed thread-safe `CVarRegistry` (`<mosaic/core/cvar.hpp>`) with JSON save/load.
  - Profiling & stats: opt-in Tracy (`-DMOSAIC_ENABLE_TRACY=ON`, `MOSAIC_PROFILE_ZONE*`, `MOSAIC_PROFILE_PLOT`, `MOSAIC_PROFILE_MESSAGE`), `FrameTimeHistory` (`p50`/`p95`/`p99`), and opt-in ECS system/query profiling (`MOSAIC_PROFILE_SYSTEMS`).
- **Application, Schedule & Modules (`mosaic::app`, `mosaic::modules`):**
  - Explicit single-process `App` and `RuntimeHost` with fixed-timestep accumulator (`FixedTimestepClock`), interpolation `alpha`, [command-line flags](../guides/runtime-and-modules.md#3-command-line-flags), and `minimized_fps`.
  - Acyclic `ModuleDesc` graph resolution (`ResolveModuleGraph`), atomic `ModuleManager` activation with reverse-order rollback, `SemVer` / `HostApiRange()`, `kToolchainAbiHash`, and development C++ hot-reload (`ShadowCopyModuleLoader`, `mosaic_hot_reload_query`, `BindEcsHotReload`).

## 2. ECS, Scene & Serialization

- **Hybrid ECS (`mosaic::ecs`):**
  - Archetype SoA storage for dense components + opt-in `StorageMode::Sparse` (`DontFragment`) for structural/tag components.
  - `World`, fluent `Spawn()` / `CreateWith()`, typed views/queries (`With`, `Without`, `Changed<T>`, `Added<T>`), parallel `ForEachParallel`, thread-safe `CommandBuffer`, double-buffered `EventQueue`, `ResourceContext`.
  - `EcsRuntime` + parallel `SystemScheduler` (`PreUpdate` through `PostUpdate`, `FrameUpdate`, `PrepareRender`, deterministic serial mode).
  - Parent-child hierarchies (`HierarchyComponent`, `SetParent`, `TrySetParent`, `UpdateTransforms`) and typed many-to-many entity relations (`AddRelation<Rel>`, `Targets<Rel>`, `Sources<Rel>`).
- **Scenes, Prefabs & Binary Persistence (`mosaic::scene`, `mosaic::serialize`):**
  - Reflection-driven `serialize::TypeRegistry` with schema versioning and forward migrators (`RegisterMigrator`).
  - JSON scene serialization/instantiation (`InstantiateSceneFromJsonText` with atomic rollback on error) and `PrefabRegistry`.
  - Versioned, FNV-1a-verified binary world persistence (`MOSW` format via `serialize::SaveWorldToBlob` / `LoadWorldFromBlob`).

## 3. Rendering, RHI & Shaders

- **RHI (`mosaic::rhi`):**
  - **Vulkan 1.3+ runtime backend** (built with Vulkan 1.4 SDK; uses Vulkan 1.4 features when present; [required device features](../../.github/SUPPORT.md#vulkan); Dynamic Rendering, Synchronization2, timeline semaphores, persistent `VkPipelineCache`, VMA, optional `volk`, `VK_EXT_device_fault` diagnostics, deferred frame-in-flight retirement).
  - **Null RHI backend** (`MOSAIC_RHI_BACKEND=null`) with full validation for GPU-less servers, unit tests, and CI.
  - Global bindless `set = 0` descriptor model (5 typed tables: `SampledImage`, `StorageImage`, `StorageBuffer`, `UniformBuffer`, `Sampler`, slot `0` invalid sentinel), `CreateTextureView`, transient aliasing heaps (`CreateTransientHeap`, `CreatePlacedTexture`), GPU timestamps, and RenderDoc capture hook (`RenderDocHook`, `ScopedFrameCapture`).
- **Frame Graph & Shared Graphics (`mosaic::gfx`):**
  - `RenderContext`, `FrameGraph` / `FrameBuilder`, automatic barrier translation (`FrameGraphSink`), viewport-sized `TargetPool`, multi-view `BeginView` / `target_prefix`, `StagingUploader`, `ShaderPipeline`, live `ShaderHotReloader`, `FrameCapture` / `ScreenshotOption` (`--screenshot`), and `HudRenderer` (quads, 9-slice, scissoring, bitmap + TrueType `HudFontAtlas`).
- **3D Rendering (`mosaic::gfx_3d`, `mosaic::anim_gfx`):**
  - Reverse-Z depth convention (`ReverseZPerspective`, `ReverseZOrtho`, `ScreenPointToRay`, Halton TAA jitter).
  - `GpuScene` (generational mesh/material handles, static/dynamic mesh updates, external GPU buffers), `EcsRenderSync`, `MeshAssets` (async loading + built-in `shape:box`/`sphere`/`cylinder`/`plane`, and geometry made while running through `RuntimeMeshComponent`), `MaterialAsset` (`*.mat.json`), `EntityPicker` (BVH picking).
  - Opt-in composable passes & `Forward3DPipeline`: `ClusteredLightingPass` (16×9×24 clusters, up to 1024 lights), `GpuCullPass` (frustum + Hi-Z), `CascadeShadowPass` (4-cascade 2×2 D32 atlas), `DepthVelocityPass`, `HzbPyramidPass`, `SsaoPass` (half-res + blur), `ForwardPbrPass` (metallic-roughness PBR, IBL, optional tessellation & parallax), `SkyDomePass`, `HdrPostProcessPass` (TAA, bloom downsample/upsample, FXAA/CAS, tonemapping), `DebugDraw` (3D lines/boxes/spheres/axes), and isolated compute skinning (`anim_gfx::GpuSkinningPass`, 4-buffer ring).
  - Off by default in `Forward3DPipeline`: `WaterSurfacePass`, `DecalPass`, `OutlinePass` and `Particle3DPass`.
  - 22 built-in Slang shader programs, from 25 files under `engine/assets/shaders_slang/`, compiled offline via `mosaic-cook`.
- **2D Rendering (`mosaic::gfx_2d`):**
  - Zero-3D standalone `Renderer2DPass`, `Camera2D`, `SpriteComponent`, `SpriteAnimationComponent`, `TilemapComponent`, 2D `ParticleEmitterComponent` (`StepParticles2D` with curves and additive blending), `Scene2DAssets` (background loading of named textures and fonts), and drawing of the UI.
- **UI (`mosaic::ui`, headless-safe):**
  - Focus moves with the mouse, Tab, the arrow keys or a gamepad (`UIFrameInput::navigate`).
  - ECS layout and widgets advanced by `StepUI`: `UIRectComponent`, `PanelComponent`, `ButtonComponent`, `TextComponent`, `UICanvasComponent`, box, grid and scroll containers, `UICheckboxComponent`, `UISliderComponent`, `UITextInputComponent`, focus, and `UIStyleSheet` (JSON, patched by packs).
  - Module `mosaic.ui` registers the widget components; `ui::AppView` says where the world is shown and what its UI took.
- **Standalone Programs (`mosaic::standalone`):** `standalone::Run` opens a window, mounts a project's packs and mods, activates its modules and runs its startup scene, also `--headless`; `mosaic_add_game_content` with `PROJECT` packages it.

## 4. Gameplay Subsystems

- **Physics (`mosaic::physics` — Jolt Physics, headless-safe):** Static/kinematic/dynamic rigid bodies, box/sphere/capsule/cylinder/convex/triangle-mesh/in-memory colliders, async collider cooking (`QueueColliderUpdate`), joints (`Fixed`, `Hinge`, `Distance`, `Point`, `Slider`, `SwingTwist`) with limits, velocity & position motors, friction and break force, capsule `CharacterControllerComponent` (slopes, steps, crouch, coyote time, root motion), raycasts (`RayCast`/`RayCastAll`), sweeps/overlaps, collision layers & groups, damping, scene gravity, forces & impulses at a point, contact events with impact speed & trigger events, `Teleport`, and transform interpolation.
- **Spatial Audio (`mosaic::audio` — miniaudio + stb_vorbis, headless-safe):** WAV, FLAC, MP3, and Ogg Vorbis; 2D/3D one-shots (32-voice priority stealing) and `AudioSourceComponent`; Music/SFX/UI buses; LRU decoded cache + chunked streaming; low-pass occlusion (`SpatialOcclusion`); `AudioOutput::Device` / `Null` / `Offline`; JSON `AudioSettings`.
- **Input (`mosaic::input`):** Named actions & axes (`ActionMap`), context stack (`PushContext`/`PopContext`), modifier chords, input buffering (`ConsumeBufferedAction`), up to 4 gamepads with deadzones and rumble/trigger rumble, mouse drag & wheel, UI capture flags, live rebinding of actions and axes, and JSON binding persistence (`SaveBindings`/`LoadBindings`).
- **Skeletal Animation (`mosaic::animation`, headless-safe):** `AnimGraphAsset` / `AnimGraphDef` / `AnimGraphContext` (`ClipSampler`, `Blend`, `BlendSpace1D`, `BlendSpace2D`, `StateMachine` with nested sub-graphs, `LayeredBlend`, `Additive`, `TwoBoneIK`, `FootIK`, `LookAt`, `Fabrik`, `RefPose`), inertialization & cross-fade transitions, sync groups, montages, animation notifies (`.animevents`), root motion extraction, locomotion warping, and foot placement on stairs and slopes (`FootPlacementComponent`) with leg joints found by name on Mixamo, Unreal, VRM and Rigify rigs.
- **Ragdolls (`mosaic::anim_physics`, headless-safe):** `RagdollComponent` with limp and powered modes, blend back to the animation, humanoid bodies built from the skeleton (`MakeHumanoidRagdoll`) or bones of your own; also finds the ground for foot placement in the physics scene.
- **AI & Navigation (`mosaic::ai`, headless-safe):** Recast/Detour `TiledNavMesh` with async background dirty-tile builds, dynamic obstacles, off-mesh links, area costs, path/raycast/surface queries; `NavigationSystem` & `NavMeshAgentComponent`; `CrowdAvoidanceSystem` & `LocalAvoidanceSolver`; `PerceptionSystem` (sight/hearing/LOS); `BehaviorTree` (`Sequence`, `Selector`, `Parallel`, decorators, `UtilitySelector`/`UtilityOption`, `Blackboard`, optional parallel `BehaviorTreeSystem`).
- **Spatial Indexing (`mosaic::spatial`, header-only, headless-safe):** `DynamicBvh` and `SpatialHash3D` (layer masks, `QueryKNearest`, per-worker `SpatialQueryScratch`) sharing a unified query grammar (`QueryAabb`, `QuerySphere`, `QueryFrustum`, `QueryRay`, `QueryRayClosest`, `QueryNearest`).

## 5. Assets, Pack #0 Modding & Offline Tooling

- **Pack #0 VFS (`mosaic::assets`):** Layered `.zip` (`ZipPack` / `ZipStreamWriter`) and directory mounts (`MountEngineDefaults`, `MountPack`, `MountPackSet`, `Unmount`, `ClearMounts`), `pack.json` dependency/conflict/cycle resolution, strict traversal/symlink containment, `AssetReader` random access, and RFC 7396 JSON Merge Patch (`ResolvePatchedJson` with `$append`, `$prepend`, `$remove`, `$mixins`, and pack attribution). `TextTable` reads translated text the same way.
- **Loaders, Caching & Hot-Reload:** `.glb`/`.gltf` via cgltf in all builds; `.fbx`/`.obj` via Assimp when `MOSAIC_ENABLE_IMPORTERS=ON`; `.ktx2`, `.dds` (DX9/DX10), and `.png`/`.jpg`/`.tga`/`.bmp`/`.psd`/`.gif`/`.hdr`/`.pic` via stb; thread-safe `AssetCache<Tag, T>` and `AsyncAssetLoader` with directory watching (`MOSAIC_ENABLE_FILE_WATCHER=ON`).
- **`mosaic-cook` CLI (`tools/mosaic_cook/`):** 7 subcommands — `validate-pack`, `pack-zip` (4 KiB-aligned Store + Deflate), `reflect-spv`, `reflect-slang`, `cook-shader` (`spirv`, `dxil`, `metal`, `hlsl`), `cook-texture` (BC4/BC5/BC7 `.ktx2` + mipmaps), and `cook-mesh` (`.fbx`/`.obj` → `.glb` + `--skeleton`).

## 6. First-Party Desktop Editor (`editor/`)

Built strictly against the installed public Mosaic SDK (`find_package(Mosaic 0.2 CONFIG REQUIRED ...)`), keeping `engine/` completely editor-free:

- **Zen-Inspired Shell & Workspaces (`editor_shell`, `editor_theme`, `editor_theme_studio`):** 5 built-in workspaces (`Compose`, `Lookdev`, `Motion`, `World & AI`, `Profile`), 8 built-in themes (`Aurora`, `Blossom`, `Ember`, `Frost`, `Obsidian`, `Orchid`, `Tidal`, `Twilight`), live Theme Studio with draft preview and `.zip` theme pack import/export, Kawase glass blur composition, Windows Mica/Acrylic backdrop, command palette (`Ctrl+K`), dynamic panel toggling/compacting/collapsing, and Zen focus mode.
- **Scene Authoring (`editor_viewport`, `editor_outliner`, `editor_inspector`, `editor_core`):** 3D viewport with camera controls, split/game camera views, `ImGuizmo` transform gizmos, selection outline, BVH entity picking, primitive creation, drag-and-drop mesh (`.glb`/`.gltf`/`.obj`/`.fbx`) & material (`*.mat.json`) placement, mesh/convex collider generation, scene hierarchy outliner, reflection-driven property inspector, and `EditId`-backed undo/redo (`UndoStack`).
- **Node Graphs & Debugging (`editor_material`, `editor_anim_graph`, `editor_ai_debug`, `editor_profiler`, `editor_console`):** Lookdev material graph with live scene preview, animation graph editor with independent undo history and compiled-node mapping, live behavior tree & blackboard viewer, 10-second `ImPlot` frame/GPU profiler with RenderDoc capture trigger, and searchable Console panel.
- **Assets, Play Mode & C++ Game Code (`editor_assets`, `editor_play`, `editor_code`):** Background-scanned Asset Browser with thumbnails, mesh preview, JSON patch diffing, and `Show in File Manager`; cloned-world Play-in-Editor (`F5`/`F6`/`F10`/`Shift+F5`) with the world's own UI; hot-reloadable project game DLLs (`game.json`) with in-editor `Build Game` (`Ctrl+B`) and floating `Output` window; external code editor integration, C++ project scaffolding (library and standalone program), module management, and C++ file templates.

## 7. Examples, Starter Template, Presets & CI

- **7 Runnable Samples (`examples/`):** `mosaic_headless`, `mosaic_dedicated_server`, `mosaic_hello_2d`, `mosaic_hello_3d`, `mosaic_vulkan_sandbox`, `mosaic_fps_sample` (with `--mod overdrive_patch`), and `mosaic_tps_sample`.
- **Project Templates:** `templates/mosaic-game/` (window, input, ECS systems, physics, 3D, mod-able content, and a pause menu with display, language and key settings) and `templates/mosaic-starter/` (headless), both over `find_package(Mosaic 0.2 CONFIG REQUIRED ...)`; `mosaic_add_game_content` packages a game with `cmake --install`.
- **Build Presets & Automation:** 17 engine CMake presets (`win-mingw-*`, `win-msvc-debug`, `linux-gcc14-*`, `linux-vulkan-*`, `linux-clang-asan-ubsan`, `linux-clang-tsan`), 8 editor CMake presets (Windows, Linux, macOS), 20+ verification/packaging scripts (`scripts/verify.py`, `check_docs.py`, `check_layering.py`, `check_header_firewall.py`, `check_comments.py`, `check_code_hygiene.py`, `check_tree_hygiene.py`, `verify_sdk.py`, `install_sdk.py`, `package_sdk.py`, `package_release.py`, `golden_frames.py`, `smoke_run.py`, `setup.py`), and 4 GitHub Actions workflows (`ci.yml`, `editor-ci.yml`, `release.yml`, `setup.yml`).

## 8. Planned vs. Out of Scope by Design

| Area | Current Status (`0.2.0`) | Direction |
|---|---|---|
| **Desktop Editor** | **Supported** in `editor/` (built on public SDK) | Ongoing feature & platform expansion (see [Roadmap](../ROADMAP.md)) |
| **Networking (Transport & Replication)** | **Not built in yet** (headless server runtime & `examples/dedicated_server` exist today) | **Planned** for a future release |
| **Additional RHI Backends (D3D12, Metal)** | **Vulkan 1.3+ & Null RHI today** (`mosaic-cook` already compiles DXIL & Metal) | **Planned** for future releases |
| **macOS & Console Ports** | **Windows & Linux CI-tested today** (the build accepts AppleClang; editor has macOS presets) | **Planned** (macOS is not built or tested in CI; consoles have no code yet) |
| **Vehicles, Cloth & Soft Bodies, Buoyancy, Height-Field Colliders** | **Not built in** (bodies, joints with motors, forces at a point and triangle meshes exist today) | No release planned yet |
| **Embedded Scripting VMs (Lua, C#, etc.)** | **Not included** | **Out of scope by design** ([Manifesto](../MANIFESTO.md) Axiom #7 — pure C++23 + hot-reload + Pack #0 JSON patches) |
| **Editor / ImGui Inside `engine/`** | **Not included** | **Out of scope by design** (editor stays decoupled in `editor/` over the public SDK) |
