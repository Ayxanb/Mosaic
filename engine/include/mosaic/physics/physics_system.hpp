#pragma once

#include <mosaic/base/defines.hpp>
#include <mosaic/ecs/system_scheduler.hpp>

namespace mosaic::physics {

/// Exclusive Physics-phase system that runs Scene::StepFixed on the scene resource with one
/// collision step; does nothing without one.
struct MOSAIC_PHYSICS_API PhysicsSystem final : ecs::System {
  [[nodiscard]] ecs::SystemDescription Describe() const override;
  void Execute(ecs::SystemContext &ctx) override;
};

} // namespace mosaic::physics
