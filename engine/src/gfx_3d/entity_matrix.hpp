#pragma once

#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/math/math.hpp>

namespace mosaic::gfx_3d {

[[nodiscard]] inline glm::mat4 ComposeLocalMatrix(const ecs::TransformComponent &tr) noexcept {
  if (tr.use_local_matrix) {
    return tr.local_matrix;
  }
  glm::mat4 local = glm::mat4_cast(tr.rotation);
  local[0] *= tr.scale.x;
  local[1] *= tr.scale.y;
  local[2] *= tr.scale.z;
  local[3] = glm::vec4(tr.position, 1.0f);
  return local;
}

[[nodiscard]] inline bool TryGetEntityWorldMatrix(const ecs::World &world, ecs::Entity entity,
                                                  glm::mat4 &out_matrix) noexcept {
  if (const auto *wt = world.TryGetConst<ecs::WorldTransformComponent>(entity)) {
    out_matrix = wt->world;
    return true;
  }
  if (const auto *tr = world.TryGetConst<ecs::TransformComponent>(entity)) {
    out_matrix = ComposeLocalMatrix(*tr);
    return true;
  }
  return false;
}

} /* namespace mosaic::gfx_3d */
