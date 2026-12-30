#pragma once

// The always-present core components: Name, the intrusive Hierarchy links, a
// Folder group tag, and the split authored Transform + computed WorldTransform
// that the rest of the engine builds on.

#include <cstring>
#include <string_view>

#include "ecs.hpp"
#include "world.hpp"
#include <mosaic/base/defines.hpp>
#include <mosaic/base/reflect.hpp>
#include <mosaic/math/math.hpp>

namespace mosaic::ecs {

/// Fixed-capacity entity name.
struct NameComponent {
  static constexpr u32 MAX_NAME = 64;
  char name[MAX_NAME] = {};

  /// Truncates to MAX_NAME - 1 bytes, not respecting UTF-8 boundaries.
  void Set(std::string_view s) noexcept {
    const u64 n = std::min<u64>(s.size(), MAX_NAME - 1);
    std::memcpy(name, s.data(), n);
    name[n] = '\0';
  }
  MOSAIC_INLINE std::string_view Get() const noexcept {
    const void *nul = std::memchr(name, '\0', MAX_NAME);
    return {name, nul ? static_cast<size_t>(static_cast<const char *>(nul) - name) : MAX_NAME};
  }
};

} // namespace mosaic::ecs

MOSAIC_REFLECT_BEGIN(::mosaic::ecs::NameComponent)
MOSAIC_REFLECT_FIELD(name)
MOSAIC_REFLECT_END()

namespace mosaic::ecs {

/// Intrusive parent, first-child and next-sibling links. Sparse, so parenting never migrates
/// archetypes. Edit through world/world_hierarchy.hpp so the links and HierarchyCache stay
/// consistent.
struct HierarchyComponent {
  static constexpr StorageMode kStorageMode = StorageMode::Sparse;

  ecs::Entity parent = ecs::InvalidEntity;
  ecs::Entity first_child = ecs::InvalidEntity;
  ecs::Entity next_sibling = ecs::InvalidEntity;
};

} // namespace mosaic::ecs

MOSAIC_REFLECT_BEGIN(::mosaic::ecs::HierarchyComponent)
MOSAIC_REFLECT_FIELD(parent)
MOSAIC_REFLECT_FIELD(first_child)
MOSAIC_REFLECT_FIELD(next_sibling)
MOSAIC_REFLECT_END()

namespace mosaic::ecs {

/// Marks an organisational group node: it has a transform, so grouping keeps children in place, but
/// renders nothing.
struct FolderComponent {
  static constexpr StorageMode kStorageMode = StorageMode::Sparse;

  /// Packed RGBA tint for tools; 0 means the default.
  u32 label_color = 0;
};

} // namespace mosaic::ecs

MOSAIC_REFLECT_BEGIN(::mosaic::ecs::FolderComponent)
MOSAIC_REFLECT_FIELD_AS(label_color, Color)
MOSAIC_REFLECT_END()

namespace mosaic::ecs {

// Around the struct: GCC and older Clang warn in the constructors that it gets implicitly.
MOSAIC_ALLOW_DEPRECATED_BEGIN
/// Parent-local transform: the component to write when moving an entity. For an entity with a
/// parent, read the final pose from WorldTransformComponent.
struct TransformComponent {
  glm::quat rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
  glm::mat4 local_matrix = glm::mat4(1.0f);
  glm::vec3 position = {};
  glm::vec3 scale = glm::vec3(1.0f);
  /// Has no effect: world::UpdateTransforms finds every change by itself.
  [[deprecated("not needed any more; remove the assignment")]] bool dirty = true;
  /// When set, local_matrix overrides position, rotation and scale.
  bool use_local_matrix = false;
};
MOSAIC_ALLOW_DEPRECATED_END

} // namespace mosaic::ecs

MOSAIC_REFLECT_BEGIN(::mosaic::ecs::TransformComponent)
MOSAIC_REFLECT_FIELD(position)
MOSAIC_REFLECT_FIELD(rotation)
MOSAIC_REFLECT_FIELD(scale)
MOSAIC_REFLECT_FIELD_META(use_local_matrix,
                          .tooltip = "Use local_matrix instead of position, rotation and scale")
MOSAIC_REFLECT_FIELD(local_matrix)
MOSAIC_REFLECT_END()

namespace mosaic::ecs {

/// Computed world transform, for reading only: world::UpdateTransforms recomputes it when a
/// TransformComponent changes, and does not notice direct writes.
struct WorldTransformComponent {
  /// last_update_frame of a transform to compute anew.
  static constexpr u64 kNeverUpdated = ~u64{0};

  glm::mat4 local = glm::mat4(1.0f);
  glm::mat4 world = glm::mat4(1.0f);
  /// World matrix of the previous update or, once that has been drawn, of the last drawn frame, for
  /// motion vectors.
  glm::mat4 prev_world = glm::mat4(1.0f);
  /// Frame of the last recompute, used to propagate changes to children.
  u64 last_update_frame = kNeverUpdated;
};

/// Adds a TransformComponent together with the WorldTransformComponent slot, so both can be read
/// immediately; the transform system fills the latter on its next run.
template <typename... Args>
inline TransformComponent &AddTransform(World &world, Entity entity, Args &&...args) {
  (void)world.Add<TransformComponent>(entity, std::forward<Args>(args)...);
  if (!world.Has<WorldTransformComponent>(entity))
    world.Add<WorldTransformComponent>(entity);
  return world.Get<TransformComponent>(entity);
}

} // namespace mosaic::ecs

MOSAIC_REFLECT_BEGIN(::mosaic::ecs::WorldTransformComponent)
MOSAIC_REFLECT_FIELD(local)
MOSAIC_REFLECT_FIELD(world)
MOSAIC_REFLECT_END()
