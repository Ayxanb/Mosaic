# Mosaic Manifesto

**Mosaic** (`mosaic::` namespace, `MOSAIC_` CMake and macro prefix) is a modular C++23 game engine spine. Every subsystem connects through an explicit, narrow interface, with one implementation of each capability and no code that is not wired into an execution path.

This document pins the seven axioms and nine canonical terms that govern every API, build rule, and architectural decision in Mosaic.

## The 7 Design Axioms

1. **One Way to Do Everything (Zero Dual Stacks)**
   Every capability has exactly one implementation and one public path. No legacy renderer beside a new renderer, no second shader pipeline, no parallel asset database. If a replacement is built, the old stack is deleted—never kept "just in case."

2. **The Engine Is a Spine, Not a Monolith**
   Mosaic provides the minimal core (`App`, `Module`, `World`, `Schedule`, `Assets`, `Scene`, `RhiDevice`) and composes optional domain capabilities (`phys`, `audio`, `anim`, `ai`, `gfx_2d`, `gfx_3d`) as pay-only-for-what-you-use modules. Headless builds link zero graphics; 2D games pay zero 3D cost.

3. **Explicit Single-Process Ownership and Deterministic Teardown**
   Every `App`, `World`, `Assets`, and `RhiDevice` has explicit ownership, explicit initialization, and deterministic reverse-order teardown within a single active `App` per process. No hidden lazy singletons or ad-hoc service locators; `EcsRuntime` owns the `World`, the game owns its `Assets` and `RhiDevice`, and the `App` holds typed references to them as services. Process-wide infrastructure (logging, job system, crash reporter, per-worker frame arenas) is explicitly initialized and torn down by the `App` lifecycle rather than assuming multi-`App` coexistence in one process.

4. **Standard Formats First; Custom Binary Only When Measured**
   Ship and ingest industry-standard formats by default: `.zip` archives, `pack.json` manifests, `.slang` / `.spv` shaders, `.glb` meshes and scenes, `.ktx2` textures, and `.ogg` / `.wav` audio. Custom binary containers or bespoke encodings are forbidden unless a benchmark proves a standard format cannot meet a concrete frame or load budget.

5. **The Base Game Is Just Pack #0**
   Mods, expansions, and DLCs use the same content path as the base game. The base game mounts as Pack #0 through the exact same `ZipPack` and RFC 7396 `Patch` pipeline used by every official expansion and community pack. If the base game cannot run as Pack #0, the asset architecture is broken.

6. **Zero Unwired Primitives**
   Code that exists only in unit tests, orphaned headers, or speculative abstractions does not belong in the engine. Every subsystem, pass, and format reader must be wired into a real execution path and proven by an end-to-end milestone.

7. **Every Public Boundary Is Honest**
   Never fake an ABI. Development hot-reload uses a same-toolchain C++23 SDK boundary guarded by `kToolchainAbiHash`—fast, type-safe, and explicit about compiler/stdlib identity. Mosaic is strictly pure C++23 with zero embedded scripting VMs: native Modules use kToolchainAbiHash in Dev and static linking in Shipping (with ThinLTO on Windows), while data mods use standard .zip + pack.json + RFC 7396 JSON Merge Patch.

## The 9-Word Ubiquitous Vocabulary

Every header, type name, log message, and design doc uses these nine terms consistently:

| Term | Meaning |
|---|---|
| **App** | Top-level explicit runtime instance owning the `Module` graph and the `Schedule` and giving access to the `World`, `Assets` and other services by type, with deterministic single-process lifecycle and teardown. |
| **Module** | Self-contained unit of engine or game capability described by `ModuleDesc`, resolved into an acyclic graph with atomic activation and rollback. |
| **World** | ECS container owning entities, archetype/sparse component storage, relations, and explicit world-scoped resources. |
| **Schedule** | Deterministic, phased execution graph of systems over a `World`, dispatched across worker threads without hidden globals. |
| **Pass** | Single unit of GPU work declared inside `FrameGraph` with explicit resource reads, writes, and lifetime transitions. |
| **Pack** | Self-contained content bundle (`.zip` or directory) described by `pack.json`, mounted in priority order starting with Pack #0 (base game). |
| **Patch** | Declarative RFC 7396 JSON Merge Patch applied by a higher-priority `Pack` to override or extend data from lower-priority packs. |
| **Assets** | Layered content loader and cache resolving canonical virtual paths across mounted `Pack`s with strict path containment. |
| **Scene** | Composable hierarchy of entities, transforms, and prefabs instantiated into a `World` from `Assets`. |
