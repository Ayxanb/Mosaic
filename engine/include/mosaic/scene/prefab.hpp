#pragma once

// Scene prefab asset registry, recursive instantiation with per-entity
// component overrides, and subtree prefab capture.

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/base/export.hpp>
#include <mosaic/base/hash.hpp>
#include <mosaic/base/json.hpp>
#include <mosaic/scene/scene.hpp>

namespace mosaic::scene {

/// Per-entity component JSON patch (RFC 7396) applied over a prefab's component payload before it
/// is read. An empty `target_entity_name` targets the prefab root; a name shared by several
/// entities patches all of them. An entity reference in `patch` is an index or a name in the prefab
/// that is patched.
struct PrefabOverride {
  std::string target_entity_name;
  std::string component_name;
  JsonValue patch;
};

/// How to place and patch one prefab instance. The override_* flags select which root transform
/// parts replace the authored ones.
struct PrefabInstanceOptions {
  mosaic::ecs::Entity parent = mosaic::ecs::InvalidEntity;
  bool override_position = false;
  glm::vec3 position{0.0f};
  bool override_rotation = false;
  glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
  bool override_scale = false;
  glm::vec3 scale{1.0f};
  /// Prepended to the names of the instance's entities.
  std::string name_prefix;
  std::vector<PrefabOverride> overrides;
  /// Limit on nested prefab references. Depth 128 and 4096 expansions are hard limits.
  u32 max_nesting_depth = 16u;
};

/// A named prefab document.
struct PrefabAsset {
  std::string id;
  JsonValue document;
};

/// The instance's root, its entities and how many component migrations ran.
struct PrefabInstanceResult {
  mosaic::ecs::Entity root = mosaic::ecs::InvalidEntity;
  std::vector<mosaic::ecs::Entity> entities;
  u32 migrations_applied = 0u;
};

/// Instance-owned registry of named prefab documents. Not thread-safe.
class MOSAIC_SCENE_API PrefabRegistry {
public:
  PrefabRegistry() = default;

  /// Fails for an empty or already registered id, or a document that is not an object or whose
  /// "entities" is not an array. Entity contents are validated at instantiation.
  [[nodiscard]] VoidResult RegisterPrefab(std::string id, JsonValue document);

  /// Returns false when unknown.
  bool UnregisterPrefab(std::string_view id);

  /// Null when unknown. Valid until that prefab is unregistered or Clear().
  [[nodiscard]] const PrefabAsset *FindPrefab(std::string_view id) const noexcept;

  [[nodiscard]] std::size_t Count() const noexcept;

  void Clear() noexcept;

private:
  mosaic::base::StringMap<PrefabAsset> prefabs_;
};

/// Serializes `root` and its hierarchy descendants into a prefab document. Fails for an empty id, a
/// dead root or a serialization error. The result is not registered.
[[nodiscard]] MOSAIC_SCENE_API Result<PrefabAsset>
CreatePrefabFromSubtree(const mosaic::ecs::World &world, mosaic::ecs::Entity root, std::string id,
                        const TypeRegistry &registry);

/// Instantiates a registered prefab into `world`, resolving nested "prefab" references, applying
/// overrides, linking the root under `options.parent` and applying root transform overrides. On
/// failure every entity it created is destroyed.
///
/// Fails with FileNotFound for an unregistered prefab, and for cycles, exceeded limits, a dead
/// parent, an override whose target name matches nothing, or invalid document content.
[[nodiscard]] MOSAIC_SCENE_API Result<PrefabInstanceResult>
InstantiatePrefab(mosaic::ecs::World &world, std::string_view prefab_id,
                  const PrefabRegistry &prefabs, const TypeRegistry &registry,
                  const PrefabInstanceOptions &options = {});

} // namespace mosaic::scene
