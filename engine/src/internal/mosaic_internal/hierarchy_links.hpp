#pragma once

#include <span>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/ecs/world.hpp>

namespace mosaic::detail {

/* An entity of a document that has no parent in it. */
inline constexpr u32 kNoParent = U32_MAX;

/* The first entity whose parents lead back to it, or kNoParent. `parents` holds one index into
   itself per entity. Linear, unlike a walk to the root for every link. */
[[nodiscard]] inline u32 FindParentCycle(std::span<const u32> parents) {
  std::vector<u32> seen_from(parents.size(), kNoParent);
  for (u32 i = 0u; i < parents.size(); ++i) {
    u32 at = i;
    while (at != kNoParent && seen_from[at] == kNoParent) {
      seen_from[at] = i;
      at = parents[at];
    }
    if (at != kNoParent && seen_from[at] == i)
      return at;
  }
  return kNoParent;
}

/* world::TrySetParent without its checks, for a loader that has proven a whole document acyclic:
   both entities are alive (or `parent` is InvalidEntity) and the link closes no cycle. */
MOSAIC_ECS_API void LinkParent(ecs::World &world, ecs::Entity child, ecs::Entity parent);

} /* namespace mosaic::detail */
