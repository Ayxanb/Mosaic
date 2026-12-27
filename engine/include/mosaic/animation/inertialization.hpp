#pragma once

// Inertialization - the modern alternative to cross-fading. Instead of sampling
// two states and blending them over a transition, we snap to the target pose
// and let a per-joint offset (the gap left behind by the old pose, plus its
// velocity) decay smoothly to zero. The result is a C1-continuous blend out of
// whatever motion was playing, with no need to keep the source state sampled -
// so it scales to large state machines. See animation/anim_graph state machine.
//

#include <mosaic/animation/pose.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <vector>

namespace mosaic::animation {

/// Cubic offset decay with x(0)=x0, x'(0)=v0 and x(duration)=x'(duration)=0; 0 afterwards or for a
/// zero duration.
MOSAIC_ANIMATION_API f32 InertializeScalar(f32 x0, f32 v0, f32 t, f32 duration);

/// quat <-> rotation-vector (axis * angle) - used to decay rotational offsets linearly.
MOSAIC_ANIMATION_API glm::vec3 QuatToRotVec(glm::quat q);
MOSAIC_ANIMATION_API glm::quat RotVecToQuat(glm::vec3 v);

/// Per-joint inertializing blend. Begin() captures the offset between the last displayed pose and
/// the new target (plus its velocity from the prior two frames); Apply() adds the decaying offset
/// to the target each frame until the duration elapses.
class MOSAIC_ANIMATION_API Inertializer {
public:
  void Reset(u32 joint_count);

  /// prev / prev2 are the last two displayed poses (for velocity); target is the new destination
  /// pose this frame; duration is the blend time.
  void Begin(const Pose &prev, const Pose &prev2, f32 dt_prev, const Pose &target, f32 duration);

  /// out = target + decaying offset. Advances the internal timer; clears Active() when done.
  void Apply(const Pose &target, f32 dt, Pose &out);

  bool Active() const noexcept { return active_; }

private:
  std::vector<glm::vec3> t0_, tv_; // translation offset + velocity
  std::vector<glm::vec3> s0_, sv_; // scale offset + velocity
  std::vector<glm::vec3> r0_, rv_; // rotation-vector offset + velocity
  f32 duration_ = 0.0f;
  f32 elapsed_ = 0.0f;
  bool active_ = false;
};

} // namespace mosaic::animation
