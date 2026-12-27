#pragma once

#include <mosaic/ecs/world.hpp>
#include <mosaic/gfx_3d/components.hpp>

namespace mosaic::gfx_3d {

/// The entity whose active CameraComponent has the highest priority, or ecs::InvalidEntity if no
/// camera is active. Equal priorities keep the first in storage order.
[[nodiscard]] inline ecs::Entity GetPrimaryCameraEntity(ecs::World &world) {
  ecs::Entity best_entity = ecs::InvalidEntity;
  const ecs::CameraComponent *best = nullptr;
  for (auto [entity, camera] : world.View<const ecs::CameraComponent>()) {
    if (!camera.active)
      continue;
    if (!best || camera.priority > best->priority) {
      best = &camera;
      best_entity = entity;
    }
  }
  return best_entity;
}

/// Component of GetPrimaryCameraEntity, or null. A structural change to the camera storage
/// invalidates the pointer.
[[nodiscard]] inline ecs::CameraComponent *GetPrimaryCamera(ecs::World &world) {
  return world.TryGet<ecs::CameraComponent>(GetPrimaryCameraEntity(world));
}

} // namespace mosaic::gfx_3d
