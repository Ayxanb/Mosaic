# Design Rules

Seven rules apply to every API, build option and design decision in Mosaic.

1. **One implementation per capability.** No old renderer beside a new one, no second shader pipeline, no second asset database. A replacement deletes what it replaces.
2. **Small core, optional modules.** `App`, `Module`, `World`, `Schedule`, `Assets`, `Scene` and `RhiDevice` are the core. `phys`, `audio`, `anim`, `ai`, `gfx_2d` and `gfx_3d` are optional. Headless builds link no graphics, and 2D games link no 3D code.
3. **Explicit ownership.** `App`, `World`, `Assets` and `RhiDevice` are created, initialized and destroyed explicitly, in reverse order, with one active `App` per process. There are no lazy singletons or service locators: `EcsRuntime` owns the `World`, the game owns its `Assets` and `RhiDevice`, and the `App` holds typed references to them. Logging, the job system, the crash reporter and the per-worker frame arenas are process-wide and are set up and torn down by the `App`.
4. **Standard formats.** `.zip` archives, `pack.json` manifests, `.slang` and `.spv` shaders, `.glb` meshes and scenes, `.ktx2` textures, `.ogg` and `.wav` audio. A custom format needs a benchmark showing that a standard one misses a frame or load budget.
5. **The base game is Pack #0.** It mounts through the same `ZipPack` and RFC 7396 patch path as expansions and mods.
6. **Nothing unwired.** Code that only tests use, headers nothing includes and speculative abstractions do not belong in the engine. Every subsystem, pass and format reader runs in a real program.
7. **No fake ABI.** Hot reload works only between builds of the same toolchain, checked with `kToolchainAbiHash`. Shipping builds link modules statically (with ThinLTO on Windows). There is no scripting VM: code mods are C++23 modules and data mods are packs.

## Terms

Headers, type names, log messages and documentation use these words.

| Term | Meaning |
|---|---|
| **App** | The runtime instance. Owns the module graph and the schedule and gives access to the `World`, `Assets` and other services by type. |
| **Module** | A unit of engine or game code described by a `ModuleDesc`. Modules form an acyclic graph and are activated or rolled back together. |
| **World** | The ECS container: entities, component storage, relations and world resources. |
| **Schedule** | The ordered phases of systems over a `World`, run on worker threads. |
| **Pass** | One unit of GPU work in the `FrameGraph`, with declared reads, writes and transitions. |
| **Pack** | A `.zip` or directory with a `pack.json`, mounted by priority. Pack #0 is the base game. |
| **Patch** | An RFC 7396 JSON Merge Patch by which a higher-priority pack changes data of a lower one. |
| **Assets** | The loader and cache that resolves virtual paths across mounted packs and keeps them inside their mounts. |
| **Scene** | A hierarchy of entities, transforms and prefabs loaded from `Assets` into a `World`. |
