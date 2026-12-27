#pragma once

// Locomotion driver bridging character movement state (velocity, grounding,
// crouch, jump, facing yaw) into AnimationGraphComponent parameters with
// exponential speed damping, stride warping, and turn-in-place detection.
// Yaw is radians about +Y: zero faces -Z and positive turns left. A model whose
// bind pose faces elsewhere is corrected where it is drawn, not here.
// Decoupled from mosaic::physics so any controller or AI agent can feed it.

#include <mosaic/base/defines.hpp>
#include <mosaic/base/export.hpp>
#include <mosaic/ecs/system.hpp>

#include <glm/glm.hpp>

namespace mosaic::animation {

/// Movement state in, damped animation parameters out. velocity is world units per second, angles
/// radians, speed_damp_rate per second. jump_requested is cleared every update.
struct LocomotionComponent {
  /// Gameplay / controller inputs
  glm::vec3 velocity{0.0f, 0.0f, 0.0f};
  bool grounded = true;
  bool crouching = false;
  bool jump_requested = false;
  f32 target_yaw = 0.0f; // desired facing

  /// Tuning
  f32 speed_damp_rate = 10.0f;
  f32 turn_in_place_threshold_rad = 1.05f; // ~60 deg
  f32 max_stride_warp = 1.35f;
  f32 reference_run_speed = 5.0f;

  /// Computed locomotion outputs
  f32 smoothed_speed = 0.0f;
  f32 move_angle_rad = 0.0f; // velocity heading relative to facing_yaw
  f32 turn_in_place_delta_rad = 0.0f;
  f32 stride_warp = 1.0f;
  f32 facing_yaw = 0.0f;
};

/// PreUpdate system that updates the component and writes speed, move_angle, vertical_speed,
/// stride_warp, turn_in_place, grounded, crouching and the jump trigger into a sibling
/// AnimationGraphComponent. Writes before the graph context is initialized are lost.
class MOSAIC_ANIMATION_API LocomotionSystem final : public ecs::System {
public:
  ecs::SystemDescription Describe() const override;
  void Execute(ecs::SystemContext &ctx) override;
};

} // namespace mosaic::animation
