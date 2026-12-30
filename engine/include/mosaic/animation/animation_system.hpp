#pragma once

// Evaluate animation and root motion into CPU poses and skinning palettes.

#include <mosaic/base/defines.hpp>
#include <mosaic/ecs/system_scheduler.hpp>

namespace mosaic {
class Assets;
} // namespace mosaic

namespace mosaic::animation {

struct GroundQuery;

/// Poses every entity with an AnimatorComponent and a SkeletonComponent and rebuilds its palette:
/// the graph when one is loaded and not paused, else the current clip. `assets` loads
/// AnimationGraphComponent::graph_path on first use and may be null when `def` is assigned
/// directly. A failed load is logged, kept in load_error and not retried while `loaded` is set; the
/// entity stays in bind pose. With `ground`, entities that have a FootPlacementComponent stand on
/// it.
MOSAIC_ANIMATION_API void UpdateAnimation(ecs::World &world, f32 dt, const Assets *assets = nullptr,
                                          const GroundQuery *ground = nullptr);

/// Update-phase system running UpdateAnimation with the Assets and GroundQuery resources.
struct MOSAIC_ANIMATION_API AnimatorSystem final : ecs::System {
  [[nodiscard]] ecs::SystemDescription Describe() const override;
  void Execute(ecs::SystemContext &ctx) override;
};

/// Built-in engine system: applies opt-in root motion to the Transform in the PostUpdate phase,
/// using the world orientation TransformSystem propagated in Update. Split from AnimatorSystem so
/// both systems' access declarations are truthful and acyclic (see animation_system.cpp).
struct MOSAIC_ANIMATION_API RootMotionSystem final : ecs::System {
  [[nodiscard]] ecs::SystemDescription Describe() const override;
  void Execute(ecs::SystemContext &ctx) override;
};

} // namespace mosaic::animation
