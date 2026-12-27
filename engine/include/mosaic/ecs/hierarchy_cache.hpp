#pragma once

// Flat BFS transform-hierarchy cache: entities laid out
// parents-before-children, partitioned into depth levels. Rebuilt only when the
// structure changes (parenting, add/remove) - a static world never pays for it.
//
// The authoritative hierarchy is the HierarchyComponent links on each entity;
// this cache is derived state owned by ecs::World and maintained by the
// functions in world/world_hierarchy.hpp and world/transforms.hpp.

#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/ecs/entity.hpp>

namespace mosaic::ecs {

/// Flat breadth-first layout of the transform hierarchy, parents before children, partitioned by
/// depth. Derived from the HierarchyComponent links, which are authoritative, and rebuilt only
/// after NotifyDirty().
struct HierarchyCache {
  /// Levels the cache can hold.
  static constexpr u32 MAX_DEPTH = 64;

  /// Level d occupies [depth_offsets[d], depth_offsets[d + 1]).
  std::vector<Entity> depth_entity_storage;
  /// Parent of each slot of depth_entity_storage, InvalidEntity for roots, so propagation needs no
  /// second lookup.
  std::vector<Entity> parent_storage;
  u32 depth_offsets[MAX_DEPTH + 1] = {};
  u32 depth_level_count = 0;

  u64 dirty_version = 1;
  u64 rebuilt_version = 0;

  /// Call after changing hierarchy links.
  MOSAIC_INLINE void NotifyDirty() noexcept { ++dirty_version; }
  MOSAIC_INLINE u64 Version() const noexcept { return dirty_version; }
  MOSAIC_INLINE bool NeedsRebuild() const noexcept { return dirty_version != rebuilt_version; }
  MOSAIC_INLINE void MarkRebuilt() noexcept { rebuilt_version = dirty_version; }
};

} // namespace mosaic::ecs
