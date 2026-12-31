#include <mosaic/animation/anim_graph.hpp> /* kImportedRigForward */
#include <mosaic/animation/foot_placement.hpp>
#include <mosaic/math/math.hpp>

#include "ik_internal.hpp"

#include <glm/gtc/quaternion.hpp>
#include <glm/gtx/quaternion.hpp> /* glm::rotation */

#include <algorithm>
#include <cmath>
#include <utility>

namespace mosaic::animation {

namespace {

constexpr glm::vec3 kUp{0.0f, 1.0f, 0.0f};
constexpr f32 kLockSpeed = 0.6f;      /* m/s: a slower foot near the ground stands */
constexpr f32 kUnlockSeconds = 0.15f; /* time in which a released foot joins the animation again */
constexpr f32 kMinKneeBend = 0.08f;   /* radians */

/* One leg during a solve. Heights and positions are in world space. */
struct Leg {
  LegJoints joints;
  glm::vec3 animated{0.0f}; /* the ankle as animated */
  glm::vec3 shown{0.0f};    /* where the lock keeps it, before the height is changed */
  glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
  f32 rest_height = 0.0f; /* of the ankle above the floor in the bind pose */
  f32 swing = 0.0f;       /* 0 on the floor, 1 clearly lifted */
};

glm::vec3 Horizontal(const glm::vec3 &v) { return {v.x, 0.0f, v.z}; }

/* Share of the way to a target that is covered in `dt`, for a time constant in seconds. */
f32 Approach(f32 dt, f32 seconds) {
  return seconds > 1e-4f ? 1.0f - std::exp(-dt / seconds) : 1.0f;
}

/* Keeps a standing foot where it stands, and lets it go when the animation has moved on. */
void UpdateLock(FootState &foot, Leg &leg, f32 lock_distance, f32 dt) {
  const glm::vec3 carried = foot.ground_velocity * dt; /* by a platform */
  /* A released foot moves with the animation again, while its distance to it fades. */
  foot.lock_position += foot.locked ? carried : leg.animated - foot.last_position;
  const f32 drift = glm::length(Horizontal(leg.animated - foot.lock_position));
  if (foot.locked && (drift > lock_distance || leg.swing > 0.5f)) {
    foot.locked = false;
    if (drift > 4.0f * lock_distance)
      foot.lock_weight = 0.0f; /* teleported */
  }
  if (!foot.locked) {
    foot.lock_weight = std::max(0.0f, foot.lock_weight - dt / kUnlockSeconds);
    const f32 moved = glm::length(Horizontal(leg.animated - foot.last_position - carried));
    if (foot.lock_weight <= 0.0f && lock_distance > 0.0f && dt > 0.0f && leg.swing < 0.3f &&
        moved < kLockSpeed * dt) {
      foot.locked = true;
      foot.lock_weight = 1.0f;
      foot.lock_position = leg.animated;
    }
  }
  const f32 hold = glm::smoothstep(0.0f, 1.0f, foot.lock_weight);
  leg.shown = leg.animated + Horizontal(foot.lock_position - leg.animated) * hold;
}

/* `normal` tilted back towards the vertical until it is at most `max_slope` away from it. */
glm::vec3 LimitSlope(const glm::vec3 &normal, f32 max_slope) {
  const f32 slope = std::acos(std::clamp(normal.y, -1.0f, 1.0f));
  if (slope <= max_slope)
    return normal;
  const glm::vec3 side = Horizontal(normal);
  const f32 length = glm::length(side);
  if (length < 1e-5f)
    return kUp;
  return side / length * std::sin(max_slope) + kUp * std::cos(max_slope);
}

/* Bends a knee that is straight or bent the wrong way a little to the front, because the solver
   keeps bending a knee the way in which it is already bent. */
void EnsureKneeBend(const assets::SkeletonAsset &skeleton, Pose &pose, IkWorkspace &ws,
                    const LegJoints &leg) {
  detail::ComputeJointWithAncestors(skeleton, pose, ws, leg.foot);
  const glm::vec3 hip(ws.model[leg.hip][3]), knee(ws.model[leg.knee][3]),
      foot(ws.model[leg.foot][3]);
  if (glm::distance(hip, knee) < 1e-5f || glm::distance(knee, foot) < 1e-5f)
    return;

  /* The knee turns on an axis across the leg, which the bind pose shows: there the toes point to
     the front. It moves with the thigh. Animated toes say nothing, as they point down in a step. */
  const auto bind = [&](u32 joint) {
    return glm::vec3(glm::inverse(skeleton.inverse_bind_matrices[joint])[3]);
  };
  const auto child = std::ranges::find(skeleton.parent_indices, static_cast<i32>(leg.foot));
  const glm::vec3 front =
      child != skeleton.parent_indices.end()
          ? bind(static_cast<u32>(child - skeleton.parent_indices.begin())) - bind(leg.foot)
          : kImportedRigForward;
  const glm::vec3 axis = glm::mat3(ws.model[leg.hip]) *
                         glm::mat3(skeleton.inverse_bind_matrices[leg.hip]) *
                         glm::cross(front, bind(leg.knee) - bind(leg.hip));
  if (glm::length(axis) < 1e-6f)
    return;
  const glm::vec3 flex = glm::normalize(axis);
  const glm::vec3 thigh = glm::normalize(knee - hip);
  const glm::vec3 shin = glm::normalize(foot - knee);
  const f32 bend = std::atan2(glm::dot(glm::cross(thigh, shin), flex), glm::dot(thigh, shin));
  if (bend < kMinKneeBend)
    detail::RotateJointWorld(skeleton, ws.model, pose, leg.knee,
                             glm::angleAxis(kMinKneeBend - bend, flex));
}

} /* namespace */

void SolveFootPlacement(const assets::SkeletonAsset &skeleton, Pose &pose,
                        const glm::mat4 &mesh_to_world, const GroundQuery &ground,
                        const ecs::World &world, ecs::Entity entity,
                        ecs::FootPlacementComponent &placement, f32 dt, IkWorkspace *workspace) {
  const u32 joint_count = skeleton.JointCount();
  if (pose.Size() < joint_count || skeleton.parent_indices.size() < joint_count ||
      skeleton.inverse_bind_matrices.size() < joint_count)
    return;
  if (placement.legs_of != skeleton.joint_names.data() || placement.legs_of_count != joint_count) {
    FindLegs(skeleton, placement.legs);
    placement.legs_of = skeleton.joint_names.data();
    placement.legs_of_count = joint_count;
    placement.started = false;
  }

  const f32 weight =
      placement.enabled && ground.cast != nullptr ? std::clamp(placement.weight, 0.0f, 1.0f) : 0.0f;
  const f32 rate = placement.started ? Approach(dt, placement.smoothing) : 1.0f;
  placement.blend += (weight - placement.blend) * rate;
  if (!placement.legs[0].IsValid() || (weight <= 0.0f && placement.blend < 1e-3f)) {
    placement.blend = placement.pelvis_offset = 0.0f;
    placement.started = false;
    return;
  }
  const f32 blend = placement.blend;

  IkWorkspace local_workspace;
  IkWorkspace &ws = workspace != nullptr ? *workspace : local_workspace;
  const glm::mat4 to_world = mesh_to_world * skeleton.global_inverse;
  const glm::mat4 to_model = glm::inverse(to_world);
  const glm::quat world_rotation = math::RotationFromMat3(glm::mat3(to_world));
  const f32 floor = mesh_to_world[3].y;

  /* Where the feet are, how high the ground below them is, and how much the pelvis must follow. */
  Leg legs[2];
  const u32 leg_count = placement.legs[1].IsValid() ? 2u : 1u;
  f32 support = 0.0f;
  f32 support_weight = 0.0f;
  for (u32 i = 0u; i < leg_count; ++i) {
    Leg &leg = legs[i];
    FootState &foot = placement.feet[i];
    leg.joints = placement.legs[i];
    detail::ComputeJointWithAncestors(skeleton, pose, ws, leg.joints.foot);
    const glm::mat4 &model = ws.model[leg.joints.foot];
    leg.animated = glm::vec3(to_world * model[3]);
    leg.rotation = world_rotation * math::RotationFromMat3(glm::mat3(model));
    const glm::mat4 bind = glm::inverse(skeleton.inverse_bind_matrices[leg.joints.foot]);
    leg.rest_height = std::max(0.02f, (mesh_to_world * bind[3]).y - floor);
    leg.swing =
        std::clamp((leg.animated.y - floor - leg.rest_height) / leg.rest_height, 0.0f, 1.0f);
    if (!placement.started)
      foot = {.lock_position = leg.animated, .last_position = leg.animated};

    UpdateLock(foot, leg, placement.lock_distance, dt);
    foot.last_position = leg.animated;

    GroundHit hit;
    const glm::vec3 origin(leg.shown.x, floor + placement.reach, leg.shown.z);
    f32 offset = 0.0f;
    glm::vec3 normal = kUp;
    foot.ground_velocity = glm::vec3(0.0f);
    if (weight > 0.0f &&
        ground.cast(ground.context, world, entity, origin, 2.0f * placement.reach, hit) &&
        hit.normal.y > 0.1f) {
      normal = LimitSlope(hit.normal, placement.max_slope);
      foot.ground_velocity = hit.velocity;
      /* Above a slope the ankle is further from the ground than its height over the sole. */
      offset =
          hit.point.y - floor + leg.rest_height * (1.0f / normal.y - 1.0f) * (1.0f - leg.swing);
    }
    /* Rise faster than sink, so that a foot does not go through the edge of a step. */
    const f32 height_rate =
        offset > foot.offset && placement.started ? Approach(dt, 0.5f * placement.smoothing) : rate;
    foot.offset += (offset - foot.offset) * height_rate;
    foot.normal = glm::normalize(glm::mix(foot.normal, normal, rate));
    support += foot.offset * (1.0f - leg.swing);
    support_weight += 1.0f - leg.swing;
  }

  /* The pelvis follows the lower foot, and a lifted foot only as far as the other one. */
  support = support_weight > 1e-3f ? support / support_weight : 0.0f;
  f32 pelvis_offset = placement.reach;
  for (u32 i = 0u; i < leg_count; ++i)
    pelvis_offset =
        std::min(pelvis_offset, glm::mix(placement.feet[i].offset, support, legs[i].swing));
  placement.pelvis_offset += (pelvis_offset - placement.pelvis_offset) * rate;
  placement.started = true;

  const u32 pelvis = detail::FindPelvisJoint(skeleton, legs[0].joints.hip,
                                             leg_count > 1u ? legs[1].joints.hip : U32_MAX);
  detail::ComputeJointWithAncestors(skeleton, pose, ws, pelvis);
  detail::MoveJoint(skeleton, ws.model, pose, pelvis,
                    glm::mat3(to_model) * (kUp * (placement.pelvis_offset * blend)));

  for (u32 i = 0u; i < leg_count; ++i) {
    const Leg &leg = legs[i];
    const FootState &foot = placement.feet[i];
    const glm::vec3 target = glm::mix(leg.animated, leg.shown + kUp * foot.offset, blend);
    EnsureKneeBend(skeleton, pose, ws, leg.joints);
    SolveTwoBoneIK(skeleton, pose, leg.joints.hip, leg.joints.knee, leg.joints.foot,
                   glm::vec3(to_model * glm::vec4(target, 1.0f)), glm::vec3(0.0f), 1.0f, &ws);

    /* The sole keeps its animated direction, turned along the slope while it is down. */
    const glm::quat along_slope =
        glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::rotation(kUp, foot.normal),
                   blend * (1.0f - leg.swing));
    detail::ComputeJointWithAncestors(skeleton, pose, ws, leg.joints.foot);
    const glm::quat now = math::RotationFromMat3(glm::mat3(ws.model[leg.joints.foot]));
    const glm::quat wanted = glm::inverse(world_rotation) * along_slope * leg.rotation;
    detail::RotateJointWorld(skeleton, ws.model, pose, leg.joints.foot, wanted * glm::inverse(now));
  }
}

} /* namespace mosaic::animation */
