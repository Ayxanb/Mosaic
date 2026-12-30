#include <cmath>

#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/world_origin.hpp>

namespace mosaic::world {

namespace detail {

void TranslateTrees(ecs::World &world, std::span<const ecs::Entity> entities, glm::vec3 offset) {
  const glm::vec4 move(offset, 0.0f);
  /* The same addition is applied to a position and to the matrix composed from it, so that both
     stay bitwise equal and the next UpdateTransforms finds nothing to do. */
  for (const ecs::Entity entity : entities) {
    auto *computed = world.TryGetUnmarked<ecs::WorldTransformComponent>(entity);
    if (computed != nullptr) {
      computed->world[3] += move;
      computed->prev_world[3] += move;
    }
    const auto *link = world.TryGetConst<ecs::HierarchyComponent>(entity);
    if (link != nullptr && world.IsValid(link->parent))
      continue;
    auto *local = world.TryGetUnmarked<ecs::TransformComponent>(entity);
    if (local == nullptr)
      continue;
    local->position += offset;
    if (local->use_local_matrix)
      local->local_matrix[3] += move;
    if (computed != nullptr)
      computed->local[3] += move;
  }
}

} /* namespace detail */

void ShiftOrigin(ecs::World &world, glm::vec3 offset) {
  if (offset == glm::vec3(0.0f))
    return;
  MOSAIC_CHECK(!world.IsIteratingQueries(), "ShiftOrigin must not run during a query");
  MOSAIC_CHECK(std::isfinite(offset.x) && std::isfinite(offset.y) && std::isfinite(offset.z),
               "ShiftOrigin requires a finite offset");
  detail::TranslateTrees(world, world.Entities(), -offset);
  world.SetOrigin(world.Origin() + glm::dvec3(offset));
}

} /* namespace mosaic::world */
