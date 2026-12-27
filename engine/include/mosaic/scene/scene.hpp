#pragma once

// Clean, GPU-free scene serialization and instantiation layer.
// Strictly instance-scoped (no global singletons) and free of GPU, RHI,
// Assimp, or AssetDatabase dependencies.

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/base/hash.hpp>
#include <mosaic/base/json.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/serialize/type_registry.hpp>
#include <mosaic/serialize/world_serializer.hpp>
#include <mosaic/ecs/transforms.hpp>
#include <mosaic/ecs/world_hierarchy.hpp>

namespace mosaic::scene {

using mosaic::serialize::PackVersionRecord;
using mosaic::serialize::TypeRegistry;

/// Entities created by a scene load, in document order, and the document's pack records.
struct SceneLoadResult {
  std::vector<mosaic::ecs::Entity> entities;
  std::vector<PackVersionRecord> source_packs;
  u32 migrations_applied = 0u;
};

/// Instantiates a JSON scene document into `world`, adding to what is there. Component data older
/// than the registered schema version is migrated; newer is rejected. "parent", the entity fields
/// of components and the targets in "relations" ({"stable name": [targets]}) are each an index into
/// "entities" or an entity name (first match wins). A document "schema_version" other than 1 is
/// rejected; without one, 1 is assumed.
/// On any error the entities created so far are destroyed.
[[nodiscard]] MOSAIC_SCENE_API Result<SceneLoadResult>
InstantiateScene(mosaic::ecs::World &world, JsonView scene_json, const TypeRegistry &registry);

/// Bounded, non-throwing JSON-text scene instantiation (never aborts on
/// malformed or deeply nested JSON under -fno-exceptions).
[[nodiscard]] MOSAIC_SCENE_API Result<SceneLoadResult>
/// InstantiateScene() from text, with size and depth limits so malformed or deeply nested input
/// returns an error.
InstantiateSceneFromJsonText(mosaic::ecs::World &world, std::string_view json_text,
                             const TypeRegistry &registry);

/// Serializes `entities` into a deterministic scene document with per-component schema version and
/// data, and `active_packs`. A parent outside `entities` is written as none. So are other
/// references to such an entity, with a warning in the log; another names each component type that
/// is left out because it has no JSON form. Fails for a dead entity.
[[nodiscard]] MOSAIC_SCENE_API Result<JsonValue>
SerializeScene(const mosaic::ecs::World &world, std::span<const mosaic::ecs::Entity> entities,
               const TypeRegistry &registry, std::span<const PackVersionRecord> active_packs = {});

/// Same as world::UpdateTransforms().
MOSAIC_SCENE_API void UpdateSceneTransforms(mosaic::ecs::World &world, u64 frame_index = 0u,
                                            bool capture_previous = true);

/// serialize::SaveWorldToBlob() returning the blob.
[[nodiscard]] MOSAIC_SCENE_API std::vector<u8> SaveWorldState(const mosaic::ecs::World &world,
                                                              const TypeRegistry &registry);

/// serialize::LoadWorldFromBlob() with a log line for loaded and skipped data.
[[nodiscard]] MOSAIC_SCENE_API Result<mosaic::serialize::WorldLoadSummary>
LoadWorldState(mosaic::ecs::World &world, const TypeRegistry &registry, std::span<const u8> blob);

} // namespace mosaic::scene
