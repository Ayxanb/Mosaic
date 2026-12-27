#include <mosaic/animation/locomotion.hpp>

#include <mosaic/animation/anim_graph.hpp>
#include <mosaic/animation/components.hpp>
#include <mosaic/ecs/system_context.hpp>
#include <mosaic/ecs/world.hpp>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace mosaic::animation {

namespace {

f32 WrapAnglePi(f32 a) {
  constexpr f32 kPi = std::numbers::pi_v<f32>;
  constexpr f32 kTwoPi = 2.0f * kPi;
  return std::isfinite(a) ? std::remainder(a, kTwoPi) : 0.0f;
}

} /* namespace */

ecs::SystemDescription LocomotionSystem::Describe() const {
  return {
      .name = "mosaic.animation.locomotion",
      .phase = ecs::SystemPhase::PreUpdate,
      .writes = ecs::ComponentIds<LocomotionComponent, ecs::AnimationGraphComponent>(),
  };
}

void LocomotionSystem::Execute(ecs::SystemContext &ctx) {
  if (!ctx.world)
    return;
  const f32 dt = std::max(ctx.dt, 0.0f);
  const f32 damp_base = dt > 0.0f ? dt : 0.0f;

  for (auto [e, loco] : ctx.world->View<LocomotionComponent>()) {
    const f32 horiz_speed =
        std::sqrt(loco.velocity.x * loco.velocity.x + loco.velocity.z * loco.velocity.z);
    const f32 alpha =
        loco.speed_damp_rate > 0.0f ? (1.0f - std::exp(-loco.speed_damp_rate * damp_base)) : 1.0f;
    loco.smoothed_speed = loco.smoothed_speed + (horiz_speed - loco.smoothed_speed) * alpha;

    if (horiz_speed > 0.05f) {
      const f32 move_yaw = std::atan2(-loco.velocity.x, -loco.velocity.z);
      loco.move_angle_rad = WrapAnglePi(move_yaw - loco.facing_yaw);
      loco.facing_yaw =
          WrapAnglePi(loco.facing_yaw + WrapAnglePi(loco.target_yaw - loco.facing_yaw) * alpha);
      loco.turn_in_place_delta_rad = 0.0f;
    } else {
      loco.move_angle_rad = 0.0f;
      const f32 yaw_delta = WrapAnglePi(loco.target_yaw - loco.facing_yaw);
      if (std::abs(yaw_delta) >= loco.turn_in_place_threshold_rad) {
        loco.turn_in_place_delta_rad = yaw_delta;
        loco.facing_yaw = WrapAnglePi(loco.facing_yaw + yaw_delta * alpha);
      } else {
        loco.turn_in_place_delta_rad = 0.0f;
      }
    }

    if (loco.reference_run_speed > 1e-4f && loco.smoothed_speed > 0.05f) {
      loco.stride_warp = std::clamp(loco.smoothed_speed / loco.reference_run_speed, 0.5f,
                                    std::max(1.0f, loco.max_stride_warp));
    } else {
      loco.stride_warp = 1.0f;
    }

    if (auto *ag = ctx.world->TryGet<ecs::AnimationGraphComponent>(e)) {
      ag->context.SetFloat("speed", loco.smoothed_speed);
      ag->context.SetFloat("move_angle", loco.move_angle_rad);
      ag->context.SetFloat("vertical_speed", loco.velocity.y);
      ag->context.SetFloat("stride_warp", loco.stride_warp);
      ag->context.SetFloat("turn_in_place", loco.turn_in_place_delta_rad);
      ag->context.SetBool("grounded", loco.grounded);
      ag->context.SetBool("crouching", loco.crouching);
      if (loco.jump_requested) {
        ag->context.SetTrigger("jump");
      }
    }
    loco.jump_requested = false;
  }
}

} /* namespace mosaic::animation */
