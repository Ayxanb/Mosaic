#include <mosaic/physics/components.hpp>
#include <mosaic/physics/interpolation.hpp>
#include <mosaic/ecs/transforms.hpp>
namespace mosaic::physics {
void ApplyTransformInterpolation(ecs::World &world, f32 alpha) {
  alpha = glm::clamp(alpha, 0.0f, 1.0f);
  /* A body at rest reports prev == curr, so the blended pose equals last
     frame's. Skip the slerp and (the costly part) the SetWorldPose recompose +
     transform-propagation dirtying, so a world full of settled rigidbodies
     costs nothing here. Thresholds sit well below sub-pixel / sub-degree
     motion; the existing !valid path leaves settled bodies untouched the same
     way, so this introduces no new visible snap. */
  constexpr f32 kPosEps2 = 1e-8f;       /* squared world-units */
  constexpr f32 kRotDot = 1.0f - 1e-6f; /* |dot(prev,curr)| above this => same orientation */
  for (auto [e, interp] : world.View<ecs::PhysicsInterpolationComponent>()) {
    if (!interp.valid)
      continue;
    const glm::vec3 dpos = interp.curr_pos - interp.prev_pos;
    if (glm::dot(dpos, dpos) < kPosEps2 &&
        glm::abs(glm::dot(interp.prev_rot, interp.curr_rot)) > kRotDot)
      continue;
    const glm::vec3 pos = glm::mix(interp.prev_pos, interp.curr_pos, alpha);
    const glm::quat rot = glm::slerp(interp.prev_rot, interp.curr_rot, alpha);
    world::SetWorldPose(world, e, pos, rot);
    interp.interpolated = true;
  }
}

ecs::SystemDescription TransformInterpolationSystem::Describe() const {
  return ecs::SystemDescription{
      .name = "mosaic.physics.interpolate",
      .phase = ecs::SystemPhase::FrameUpdate,
      .reads = {ecs::ComponentIdFor<ecs::PhysicsInterpolationComponent>(),
                ecs::ComponentIdFor<ecs::TransformComponent>(),
                ecs::ComponentIdFor<ecs::HierarchyComponent>(),
                ecs::ComponentIdFor<ecs::WorldTransformComponent>()},
      .writes = {ecs::ComponentIdFor<ecs::TransformComponent>(),
                 ecs::ComponentIdFor<ecs::PhysicsInterpolationComponent>()},
  };
}

void TransformInterpolationSystem::Execute(ecs::SystemContext &ctx) {
  if (!ctx.world)
    return;
  ApplyTransformInterpolation(*ctx.world, ctx.fixed_alpha);
}

} /* namespace mosaic::physics */
