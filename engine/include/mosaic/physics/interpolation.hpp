#pragma once

#include <mosaic/ecs/system.hpp>

namespace mosaic::physics {
/// Writes each moving body's transform as the blend of its last two fixed-step poses; `alpha` is
/// clamped to [0, 1].
MOSAIC_PHYSICS_API void ApplyTransformInterpolation(ecs::World &world, f32 alpha);
/// Frame-update system applying the interpolation with the context's fixed_alpha.
struct MOSAIC_PHYSICS_API TransformInterpolationSystem final : ecs::System {
  ecs::SystemDescription Describe() const override;
  void Execute(ecs::SystemContext &context) override;
};
} // namespace mosaic::physics
