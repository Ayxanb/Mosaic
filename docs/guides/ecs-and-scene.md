# ECS & Scene

Mosaic's ECS (`mosaic::ecs`) is a standalone, GPU-free **Hybrid Archetype SoA + SparseSet** kernel paired with a data-driven JSON scene/prefab layer (`mosaic::scene`) and versioned binary world persistence (`mosaic::serialize`).

## 1. Archetype SoA vs SparseSet Storage

- **Default (Archetype SoA):** Dense components (`TransformComponent`, `WorldTransformComponent`, `CameraComponent`, `LightComponent`, `RenderMeshRefComponent`) live in cache-friendly archetype columns for fast linear iteration.
- **Opt-In Sparse (`StorageMode::Sparse`):** Tag or structural components that change frequently (e.g., `HierarchyComponent`, `FolderComponent`) opt into sparse storage (`DontFragment`) so adding/removing them never triggers expensive archetype table migrations.

```cpp
struct TagSelected {
  static constexpr mosaic::ecs::StorageMode kStorageMode = mosaic::ecs::StorageMode::Sparse;
};
```

## 2. Creating Entities & Querying

Include `<mosaic/ecs/world.hpp>` and `<mosaic/ecs/components_core.hpp>`:

```cpp
mosaic::ecs::World world;

/* Fluent spawn builder */
const auto player = world.Spawn()
                        .With(mosaic::ecs::TransformComponent{.position = {0.0f, 1.0f, 0.0f}})
                        .Emplace<mosaic::ecs::WorldTransformComponent>()
                        .Id();

/* Single-transition creation (zero intermediate archetype migrations) */
const auto crate = world.CreateWith(mosaic::ecs::TransformComponent{.position = {2.0f, 0.5f, 0.0f}},
                                    mosaic::ecs::WorldTransformComponent{});

/* Helper pairing local + world transform */
const auto lamp = world.Create();
mosaic::ecs::AddTransform(world, lamp).position = {0.0f, 4.0f, 0.0f};
```

- **Transform invariant:** Always **write** `TransformComponent`. Always **read** `WorldTransformComponent::world` after calling `mosaic::world::UpdateTransforms(world, frame_index, true)`.
- **Add vs Set:** `world.Add<T>` requires that the entity has no `T` yet and aborts otherwise; `world.Set<T>` adds or replaces. `CommandBuffer::Add` and `Set` both replace at `Flush()`, because parallel systems cannot see each other's records.
- **Component names:** Types with the same name in the anonymous namespaces of two files are different components. Give a component declared inside a function a unique name: Clang cannot tell such types apart, and two of them with the same name and layout share storage (with different layouts, adding the second aborts).
- **Change detection:** `Changed<T>` and `Added<T>` query filters compare against ticks. `EcsRuntime` advances the tick each fixed step and `SystemScheduler` after every system, so a system using `ctx.last_run_tick` sees each later write once, even one made in the same step; if you use a `World` on its own, call `world.AdvanceTick()` after each read pass. Stored ticks older than about 2^30 are clamped so they never wrap round to look new: `SystemScheduler::Run()` does it, and without a scheduler call `world.MaintainChangeTicks()` between steps.
- **Structural mutations:** Never create/destroy entities or add/remove components directly while iterating a `Query` (guarded by `MOSAIC_ASSERT`). Record mutations into `CommandBuffer` and flush after iteration.

## 3. `EcsRuntime` & Parallel `SystemScheduler`

Include `<mosaic/ecs/ecs_runtime.hpp>`:

- Bridges `mosaic::App::MainSchedule()` to `ecs::World`, `SystemScheduler`, `ResourceContext`, `CommandBuffer`, and an `EventQueue` it swaps at the start of every fixed step (`Events()`, also a resource).
- Call `ecs_runtime.AttachTo(app)` so the host's schedule (or `app.StepFixed(dt)`) drives every ECS phase. `PreUpdate` to `PostUpdate` run per fixed step; `FrameUpdate` and `PrepareRender` run once per rendered frame. The attachment is removed by `Detach()` or the runtime's destructor.
- Systems see every `App` service through `ctx.resources.TryGet<T>()`. Resources added to `ecs_runtime.Resources()` take precedence. `World` holds entity state only.
- Register systems with `ecs_runtime.RegisterSystem(...)`, which tags them with the module being activated; `ecs_runtime.UnregisterModule(id)` removes all of a module's systems and resources together.
- `Scheduler().Register(...)` returns an error for a duplicate name, and `Build()` for a dependency cycle or an unknown `before` / `after` name; check both.
- `SystemContext::deterministic` (set when the app runs with `--mosaic-serial`) runs systems one at a time in a fixed topological order.
- `Run()` recompiles the scheduler after `Scheduler().Register(...)` or `UnregisterModule`; `Rebuild()` does it early and reports errors.

### Recipe: a system, a filter and deferred commands

A system declares what it touches, iterates, and records structural changes in `ctx.commands`. The buffer is applied after the phase.

```cpp
#include <memory>

#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/ecs_runtime.hpp>

struct Lifetime {
  f32 seconds = 1.0f;
};

struct Doomed {
  static constexpr mosaic::ecs::StorageMode kStorageMode = mosaic::ecs::StorageMode::Sparse;
};

class LifetimeSystem final : public mosaic::ecs::System {
public:
  [[nodiscard]] mosaic::ecs::SystemDescription Describe() const override {
    mosaic::ecs::SystemDescription desc;
    desc.name = "game.lifetime";
    desc.phase = mosaic::ecs::SystemPhase::Update;
    desc.writes = mosaic::ecs::ComponentIds<Lifetime>();
    return desc;
  }

  void Execute(mosaic::ecs::SystemContext &ctx) override {
    ctx.world->View<Lifetime, mosaic::ecs::Without<Doomed>>().Each(
        [&ctx](mosaic::ecs::Entity entity, Lifetime &lifetime) {
          lifetime.seconds -= ctx.dt;
          if (lifetime.seconds <= 0.0f) {
            ctx.commands.Destroy(entity);
          }
        });
  }
};

mosaic::VoidResult RegisterGameSystems(mosaic::ecs::EcsRuntime &ecs) {
  MOSAIC_TRY(ecs.RegisterSystem(std::make_unique<LifetimeSystem>()));
  return {};
}
```

Where each phase runs in a frame:

```mermaid
flowchart TD
    subgraph Fixed["each fixed step"]
        A["PreUpdate, PrePhysics, Physics, PostPhysics"] --> B["Update, PostUpdate"]
    end
    subgraph Frame["once per rendered frame"]
        C["FrameUpdate"] --> D["PrepareRender"]
    end
    Fixed --> Frame
```

The app schedule stage `Physics` runs the first box of the fixed step and `Update` the second. Each phase ends with a command buffer flush. `EcsRuntime` does not run `SystemPhase::Render` or `SystemPhase::Present`.

## 4. Entity Hierarchy & Relations

- Parent-child hierarchy lives in `<mosaic/ecs/world_hierarchy.hpp>` (`SetParent`, `TrySetParent`, `DestroyEntity`), stored in the sparse `HierarchyComponent`. `TrySetParent` returns `false` for an invalid request, such as a cycle.
- Typed many-to-many relations are declared as empty types and added with `world.AddRelation<Rel>(source, target)`; query them with `Targets<Rel>` and `Sources<Rel>`.

```cpp
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/ecs/transforms.hpp>
#include <mosaic/ecs/world_hierarchy.hpp>

struct Targeting {};

void BuildTurret(mosaic::ecs::World &world, u64 frame_index) {
  const auto base = world.Create();
  mosaic::ecs::AddTransform(world, base).position = {4.0f, 0.0f, 0.0f};

  const auto barrel = world.Create();
  mosaic::ecs::AddTransform(world, barrel).position = {0.0f, 1.0f, 0.0f};
  mosaic::world::SetParent(world, barrel, base);

  const auto enemy = world.Create();
  world.AddRelation<Targeting>(barrel, enemy);

  /* The barrel's world matrix now includes the base's position. */
  mosaic::world::UpdateTransforms(world, frame_index);

  /* Destroys the base. The barrel stays and becomes a root. */
  mosaic::world::DestroyEntity(world, base);
}
```

## 5. JSON Scenes, Prefabs & Schema Migrations

Include `<mosaic/scene/scene.hpp>` and `<mosaic/scene/prefab.hpp>`:

- **`mosaic::serialize::TypeRegistry`** is the one table of serializable types, used by scenes, prefabs, binary world state and migrations. Create one, `app.Provide(&types)` before activating modules, and each module registers its components (and removes them on deactivation). Core components and `ecs::ChildOf` are built in.
- Register your own with `types.Register<T>("stable_name", "Display Name", "Group")`. A `REFLECT`'d type gets its JSON form automatically: `MOSAIC_REFLECT_ENUM`'d enums are stored by name, and integers are range-checked. For a custom layout, call `DescribeComponent<T>(...)`, replace `read_json` / `write_json`, and pass the result to `types.Register(desc)`. Types with fields JSON cannot express, such as a list of `ecs::Entity` or a struct without `REFLECT`, are saved in binary world state only; `SerializeScene` logs a warning that names them.
- `ecs::Entity` fields and registered relations are stored as indices into the document's `entities`, and resolved once all of them exist. A document may also use an entity's name. A reference to an entity that is not being saved is stored as none, with a warning.
- Set `schema_version` on the descriptor and add forward migrations with `types.RegisterMigrator(name, from_ver, to_ver, fn)`, where `fn` edits the component payload as a `mosaic::JsonValue &` (`Take`, `Set`, `Erase`). Documents newer than the registered version are rejected.
- Use `InstantiateSceneFromJsonText(world, json_text, registry)` for bounded, non-throwing parsing safe under `-fno-exceptions`. Failed loads roll back partially created entities automatically.
- Use `PrefabRegistry` to define and instantiate reusable entity templates (used by `examples/fps_sample/`).

### Recipe: register a component, spawn a prefab, save and load

```mermaid
flowchart LR
    T["TypeRegistry"] --> P["PrefabRegistry: JSON documents"]
    P -->|InstantiatePrefab| W["World"]
    T --> W
    W -->|SaveWorldToBlob| B["MOSW bytes"]
    B -->|LoadWorldFromBlob| W2["World"]
```

```cpp
#include <span>
#include <vector>

#include <mosaic/base/json.hpp>
#include <mosaic/base/reflect.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/scene/prefab.hpp>
#include <mosaic/serialize/type_registry.hpp>
#include <mosaic/serialize/world_serializer.hpp>

struct Health {
  u32 points = 100u;
};
MOSAIC_REFLECT_BEGIN(Health)
MOSAIC_REFLECT_FIELD(points)
MOSAIC_REFLECT_END()

mosaic::VoidResult SpawnAndSave(std::vector<u8> &save) {
  mosaic::serialize::TypeRegistry types;
  MOSAIC_TRY(types.Register<Health>("game.health", "Health", "Game"));

  MOSAIC_TRY_ASSIGN(mosaic::JsonValue document, mosaic::JsonValue::Parse(R"json({
    "schema_version": 1,
    "entities": [
      {"parent": null, "components": {
        "name": {"version": 1, "data": {"name": "Crate"}},
        "game.health": {"version": 1, "data": {"points": 40}}}}
    ]})json"));

  mosaic::scene::PrefabRegistry prefabs;
  MOSAIC_TRY(prefabs.RegisterPrefab("crate", std::move(document)));

  mosaic::ecs::World world;
  MOSAIC_TRY_ASSIGN(const auto spawned,
                   mosaic::scene::InstantiatePrefab(world, "crate", prefabs, types));
  world.Get<Health>(spawned.root).points -= 10u;

  mosaic::serialize::SaveWorldToBlob(world, types, save);

  mosaic::ecs::World restored;
  MOSAIC_TRY(mosaic::serialize::LoadWorldFromBlob(restored, types, save));
  return {};
}
```

## 6. Loading While the Game Runs, and Large Distances

`InstantiateScene` does all of its work before it returns, which is right for a menu or a level behind a loading screen. `scene::SceneLoader` in `<mosaic/scene/scene_loader.hpp>` does the same in the background: it reads, parses and creates the entities on worker threads, in a world of their own, and `Update()` moves them into the running world when they are finished. Unloading destroys the entities a few at a time.

The loader has no opinion on what should be loaded when. That may be the next room, the level after this one or the surroundings of the player, and it is the game that decides:

```cpp
#include <string_view>

#include <mosaic/assets/assets.hpp>
#include <mosaic/scene/scene_loader.hpp>

struct Annex {
  mosaic::scene::SceneHandle scene{};
  glm::dvec3 position{120.0, 0.0, -40.0};

  /* Loads the annex when the player comes near and drops it when they are far away again. */
  void Update(mosaic::scene::SceneLoader &loader, const glm::dvec3 &player) {
    const f64 distance = glm::distance(player, position);
    if (!scene.IsValid() && distance < 200.0) {
      scene = loader.Load("scenes/annex.scene.json", position);
    } else if (scene.IsValid() && distance > 250.0) {
      loader.Unload(scene);
      scene = {};
    }
  }
};

mosaic::Result<mosaic::JsonValue> ReadScene(const mosaic::Assets &assets, std::string_view path) {
  MOSAIC_TRY_ASSIGN(const std::string text, assets.ReadText(path));
  return mosaic::JsonValue::Parse(text);
}

/* Once:       mosaic::scene::SceneLoader loader(world, types, [&](std::string_view path) {
                 return ReadScene(assets, path); });
   Each frame: annex.Update(loader, player_position); loader.Update(); */
```

- A scene arrives in one frame, all of it or, after an error, none of it (`Status`, `LoadError`). Several small scenes spread the work better than a large one.
- JSON functions and migrators in the `TypeRegistry` run on worker threads while scenes load. They may use nothing but the world they are given, and no types may be registered meanwhile.
- To fill a world in some other way, by generating it for example, create the entities in a separate `ecs::World` on a worker thread and hand them over with `World::MoveEntitiesFrom`.

Positions are `f32`, which resolve 0.5 mm at 4 km from the origin but only 8 mm at 100 km: things begin to shake. A game that goes that far moves the origin of the world with the player, with `<mosaic/ecs/world_origin.hpp>`:

```cpp
#include <mosaic/ecs/world_origin.hpp>

/* Between frames, before the world is updated. */
void KeepNearOrigin(mosaic::ecs::World &world, const glm::vec3 &player) {
  if (glm::length(player) > 4000.0f)
    mosaic::world::ShiftOrigin(world, glm::round(player));
}
```

Nothing moves on the screen. Transforms, the renderer's history, navigation and playing sounds follow by themselves. Physics bodies do not yet, so do not shift a world that simulates any. `World::Origin()` tells where the world is now, in `f64` metres. `ToAbsolute` and `FromAbsolute` convert, for example for a map or for `SceneLoader::Load`, which takes absolute positions. Positions that the game itself keeps, in components or elsewhere, are its own to move: `OriginTracker::Moved` says by how much. A shift touches everything in the world, so do it every few kilometres and not every frame.

## 7. Binary Persistence (`MOSW`)

`SaveWorldToBlob` / `LoadWorldFromBlob` in `<mosaic/serialize/world_serializer.hpp>` are the single binary persistence path. A `MOSW` blob is FNV-1a checksummed and stores all alive entities, reflected (`MOSAIC_REFLECT_BEGIN`) and tag components, and entity relations. Large opaque payloads (terrain, voxels) belong in reflected components as `Blob` / `Array` fields, which migrate with the component schema. Loading checks that `HierarchyComponent` links and `ChildOf` edges agree and contain no cycle. Failed loads roll back every created entity. The blob also holds `World::Origin()`: an empty world takes it over, and in any other the loaded transforms are converted.

Only types in the `TypeRegistry` are saved. It starts with the core components and `ChildOf`, and the domain modules add theirs when they are activated; register the 2D, light, camera and mesh reference components yourself (`types.Register<T>(...)`) if a blob must hold them. Runtime state outside a `REFLECT` list comes back with its default value.

The bytes are deterministic, so a blob can serve as a play-mode or rollback checkpoint and two blobs can be compared:

```cpp
#include <vector>

#include <mosaic/serialize/world_serializer.hpp>

mosaic::VoidResult Rewind(mosaic::ecs::World &world, const mosaic::serialize::TypeRegistry &types,
                         const std::vector<u8> &checkpoint) {
  world.Clear();
  MOSAIC_TRY(mosaic::serialize::LoadWorldFromBlob(world, types, checkpoint));
  return {};
}
```

Loading creates new entity handles, so whatever holds handles outside the world (a selection, a spatial index) must look them up again. `examples/dedicated_server` rewinds to a checkpoint this way and checks that the replay ends in the same bytes.

The format exists because scene JSON is too slow for checkpoints. The benchmark `world blob against scene JSON` in `tests/bench/test_perf_bench.cpp` measured this for 20,000 entities (GCC 14 Release, WSL 2, one run):

| | Save | Load | Size |
| :--- | :--- | :--- | :--- |
| `MOSW` blob | 20 ms | 18 ms | 6.2 MB |
| Scene JSON | 76 ms | 174 ms | 4.9 MB |

The blob is larger, so use JSON for content that is edited or shipped and the blob for state that is saved and loaded while the game runs.

## 8. JSON Helper Note

Public headers expose exactly two JSON layers; no public header includes `nlohmann/json.hpp`:
- **`mosaic::JsonValue` / `mosaic::JsonView`** (`<mosaic/base/json.hpp>`) — Opaque PIMPL DOM (owning value plus non-owning read-only view) used by scene codecs, schema migrators, prefabs, and `ResolvePatchedJson`. Parsing is bounded and never aborts under `-fno-exceptions`.
- **`mosaic::core::SaveJson` / `LoadJson`** (`<mosaic/core/json_reflect.hpp>`) — Reflection-driven struct serialization (`MOSAIC_REFLECT_BEGIN` / `MOSAIC_REFLECT_FIELD`); `ReadJsonObject` / `WriteJsonObject` apply the same contract to an in-memory `JsonValue`.
