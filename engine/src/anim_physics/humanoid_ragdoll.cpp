#include <mosaic/anim_physics/ragdoll.hpp>

#include <mosaic/animation/anim_graph.hpp> /* kImportedRigForward */
#include <mosaic/animation/humanoid.hpp>

#include <algorithm>
#include <cmath>

/* Human proportions as shares of the leg length from hip to ankle, and masses as shares of the body
   mass after Winter, Biomechanics and Motor Control of Human Movement. */

namespace mosaic::anim_physics {

namespace {

using animation::BodyPart;

struct Humanoid {
  const assets::SkeletonAsset &skeleton;
  std::vector<BodyPart> parts;
  std::vector<glm::vec3> positions; /* of the joints in the bind pose */
  glm::vec3 up{0.0f, 1.0f, 0.0f};
  glm::vec3 front = animation::kImportedRigForward;
  f32 leg = 0.0f; /* length */

  /* The closest joint above `joint` that is one of a body part, or U32_MAX. */
  [[nodiscard]] u32 PartAbove(u32 joint) const {
    for (i32 at = skeleton.parent_indices[joint]; at >= 0;
         at = skeleton.parent_indices[static_cast<u32>(at)]) {
      if (parts[static_cast<u32>(at)] != BodyPart::None)
        return static_cast<u32>(at);
    }
    return U32_MAX;
  }

  [[nodiscard]] bool IsBelow(u32 joint, u32 ancestor) const {
    i32 at = static_cast<i32>(joint);
    while (at >= 0 && at != static_cast<i32>(ancestor))
      at = skeleton.parent_indices[static_cast<u32>(at)];
    return at >= 0;
  }

  /* The first joint of `part` below `joint`, or U32_MAX. */
  [[nodiscard]] u32 PartBelow(u32 joint, BodyPart part) const {
    for (u32 j = joint + 1u; j < parts.size(); ++j) {
      if (parts[j] == part && IsBelow(j, joint))
        return j;
    }
    return U32_MAX;
  }
};

glm::vec3 NormalizeOr(const glm::vec3 &v, const glm::vec3 &fallback) {
  const f32 length = glm::length(v);
  return length > 1e-6f ? v / length : fallback;
}

/* Finds out how the rig stands, which exporters do not agree on. False without any size. */
bool Measure(Humanoid &body, u32 pelvis) {
  animation::LegJoints legs[2];
  const u32 leg_count = animation::FindLegs(body.skeleton, legs);
  if (leg_count > 0u) {
    glm::vec3 up(0.0f), front(0.0f);
    for (u32 i = 0u; i < leg_count; ++i) {
      const glm::vec3 hip = body.positions[legs[i].hip], knee = body.positions[legs[i].knee],
                      foot = body.positions[legs[i].foot];
      body.leg +=
          (glm::distance(hip, knee) + glm::distance(knee, foot)) / static_cast<f32>(leg_count);
      up += hip - foot;
      const auto toe =
          std::ranges::find(body.skeleton.parent_indices, static_cast<i32>(legs[i].foot));
      if (toe != body.skeleton.parent_indices.end())
        front +=
            body.positions[static_cast<size_t>(toe - body.skeleton.parent_indices.begin())] - foot;
    }
    body.up = NormalizeOr(up, body.up);
    body.front = NormalizeOr(front - body.up * glm::dot(front, body.up), body.front);
  } else if (const u32 head = body.PartBelow(pelvis, BodyPart::Head); head != U32_MAX) {
    const glm::vec3 torso = body.positions[head] - body.positions[pelvis];
    body.up = NormalizeOr(torso, body.up);
    body.leg = 1.3f * glm::length(torso);
  }
  body.front = NormalizeOr(body.front - body.up * glm::dot(body.front, body.up),
                           glm::vec3(1.0f, 0.0f, 0.0f));
  return body.leg > 1e-6f;
}

/* A capsule around the axis from a to b that ends at both points, as far as it is long enough. */
void Fit(RagdollBone &bone, const glm::vec3 &a, const glm::vec3 &b, f32 radius) {
  const glm::vec3 along = NormalizeOr(b - a, glm::vec3(0.0f, 1.0f, 0.0f));
  const f32 length = std::max(glm::distance(a, b), 1e-4f);
  const f32 inset = std::min(radius, 0.45f * length);
  bone.start = a + along * inset;
  bone.end = a + along * (length - inset);
  bone.radius = radius;
}

/* Makes `bone` a hinge that bends towards `toward`, starting from the bend of the bind pose. */
void Hinge(RagdollBone &bone, const glm::vec3 &upper, const glm::vec3 &lower,
           const glm::vec3 &toward, f32 max_bend) {
  const glm::vec3 along = NormalizeOr(lower, glm::vec3(0.0f, -1.0f, 0.0f));
  const glm::vec3 bent = glm::cross(NormalizeOr(upper, along), along);
  bone.type = ecs::JointType::Hinge;
  bone.axis = NormalizeOr(glm::cross(along, toward), glm::vec3(1.0f, 0.0f, 0.0f));
  /* A rig whose limb is already bent shows the axis better than its front does. */
  f32 bend = 0.0f;
  if (glm::length(bent) > 0.15f && glm::dot(bent, bone.axis) > 0.0f) {
    bone.axis = glm::normalize(bent);
    bend = std::asin(std::min(glm::length(bent), 1.0f));
  }
  bone.min_limit = -bend - 0.05f;
  bone.max_limit = std::max(max_bend - bend, 0.05f);
}

void Ball(RagdollBone &bone, f32 swing, f32 twist, const glm::vec3 &center = glm::vec3(0.0f)) {
  bone.type = ecs::JointType::SwingTwist;
  bone.swing_limit = swing;
  bone.min_limit = -twist;
  bone.max_limit = twist;
  bone.center = center;
}

} /* namespace */

Result<std::vector<RagdollBone>> MakeHumanoidRagdoll(const assets::SkeletonAsset &skeleton,
                                                     f32 mass) {
  const u32 count = skeleton.JointCount();
  if (skeleton.parent_indices.size() < count || skeleton.inverse_bind_matrices.size() < count)
    return std::unexpected(Error{ErrorCategory::InvalidArgument, "Incomplete skeleton"});
  Humanoid body{.skeleton = skeleton, .parts = {}, .positions = {}};
  body.parts.reserve(count);
  body.positions.reserve(count);
  u32 pelvis = U32_MAX;
  for (u32 j = 0u; j < count; ++j) {
    if (skeleton.parent_indices[j] >= static_cast<i32>(j))
      return std::unexpected(
          Error{ErrorCategory::InvalidArgument, "Skeleton has a joint before its parent"});
    body.parts.push_back(animation::ClassifyJoint(skeleton.joint_names[j]));
    body.positions.emplace_back(glm::inverse(skeleton.inverse_bind_matrices[j])[3]);
    if (pelvis == U32_MAX && body.parts[j] == BodyPart::Pelvis)
      pelvis = j;
  }
  if (animation::LegJoints legs[2];
      pelvis == U32_MAX && animation::FindLegs(skeleton, legs) == 2u) {
    /* A pelvis with another name is where the legs meet. */
    i32 at = static_cast<i32>(legs[0].hip);
    while (at >= 0 && !body.IsBelow(legs[1].hip, static_cast<u32>(at)))
      at = skeleton.parent_indices[static_cast<u32>(at)];
    if (at >= 0) {
      pelvis = static_cast<u32>(at);
      body.parts[pelvis] = BodyPart::Pelvis;
    }
  }
  if (pelvis == U32_MAX || !Measure(body, pelvis))
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument,
              "No legs or pelvis were found by joint names; set the ragdoll's bones"});

  const glm::vec3 up = body.up, front = body.front;
  const f32 unit = body.leg;
  std::vector<RagdollBone> bones;
  std::vector<i32> bone_of(count, -1);
  for (u32 j = pelvis; j < count; ++j) {
    const BodyPart part = body.parts[j];
    if (part == BodyPart::None || !body.IsBelow(j, pelvis))
      continue;
    const u32 above = body.PartAbove(j);
    if (j != pelvis && body.parts[above] == part)
      continue; /* the rest of a chain, such as the upper spine, moves with its first joint */
    const glm::vec3 at = body.positions[j];
    RagdollBone bone{.joint = j};
    switch (part) {
    case BodyPart::Pelvis: {
      if (j != pelvis)
        continue;
      animation::LegJoints legs[2];
      const bool two = animation::FindLegs(skeleton, legs) == 2u;
      const glm::vec3 side = glm::cross(up, front) * (0.12f * unit);
      const glm::vec3 a = two ? body.positions[legs[0].hip] : at + side;
      const glm::vec3 b = two ? body.positions[legs[1].hip] : at - side;
      bone.start = a;
      bone.end = glm::distance(a, b) > 1e-4f * unit ? b : a - side;
      bone.radius = 0.13f * unit;
      bone.mass = 0.142f;
      break;
    }
    case BodyPart::Spine: {
      u32 top = body.PartBelow(j, BodyPart::Neck);
      if (top == U32_MAX)
        top = body.PartBelow(j, BodyPart::Head);
      Fit(bone, at, top != U32_MAX ? body.positions[top] : at + up * (0.55f * unit), 0.15f * unit);
      bone.mass = 0.355f;
      Ball(bone, 0.5f, 0.4f);
      break;
    }
    case BodyPart::Neck:
    case BodyPart::Head: {
      if (part == BodyPart::Head && body.parts[above] == BodyPart::Neck)
        continue; /* moves with the neck */
      const u32 head = part == BodyPart::Head ? j : body.PartBelow(j, BodyPart::Head);
      const glm::vec3 base = head != U32_MAX ? body.positions[head] : at + up * (0.1f * unit);
      Fit(bone, base - up * (0.02f * unit), base + up * (0.24f * unit), 0.115f * unit);
      bone.mass = 0.081f;
      Ball(bone, 0.6f, 0.8f);
      break;
    }
    case BodyPart::UpperArm: {
      const u32 elbow = body.PartBelow(j, BodyPart::LowerArm);
      if (elbow == U32_MAX)
        continue;
      Fit(bone, at, body.positions[elbow], 0.055f * unit);
      bone.mass = 0.028f;
      /* An arm reaches the front and the head much better than the back. */
      const glm::vec3 out = at - body.positions[pelvis];
      const glm::vec3 side = glm::cross(up, front);
      const f32 sign = glm::dot(out, side) < 0.0f ? -1.0f : 1.0f;
      Ball(bone, 1.5f, 0.9f, glm::normalize(side * (0.6f * sign) - up * 0.5f + front * 0.6f));
      break;
    }
    case BodyPart::LowerArm: {
      const u32 hand = body.PartBelow(j, BodyPart::Hand);
      const u32 upper = above;
      if (hand == U32_MAX || body.parts[upper] != BodyPart::UpperArm)
        continue;
      Fit(bone, at, body.positions[hand], 0.042f * unit);
      bone.mass = 0.016f;
      Hinge(bone, at - body.positions[upper], body.positions[hand] - at, front, 2.5f);
      break;
    }
    case BodyPart::Hand: {
      if (body.parts[above] != BodyPart::LowerArm)
        continue;
      const glm::vec3 along = NormalizeOr(at - body.positions[above], -up);
      Fit(bone, at, at + along * (0.19f * unit), 0.04f * unit);
      bone.mass = 0.006f;
      Ball(bone, 0.8f, 0.3f);
      break;
    }
    case BodyPart::UpperLeg: {
      const u32 knee = body.PartBelow(j, BodyPart::LowerLeg);
      if (knee == U32_MAX)
        continue;
      Fit(bone, at, body.positions[knee], 0.085f * unit);
      bone.mass = 0.1f;
      Ball(bone, 1.0f, 0.5f, glm::normalize(front * 0.75f - up)); /* bends far to the front only */
      break;
    }
    case BodyPart::LowerLeg: {
      const u32 foot = body.PartBelow(j, BodyPart::Foot);
      if (foot == U32_MAX || body.parts[above] != BodyPart::UpperLeg)
        continue;
      Fit(bone, at, body.positions[foot], 0.06f * unit);
      bone.mass = 0.0465f;
      Hinge(bone, at - body.positions[above], body.positions[foot] - at, -front, 2.5f);
      break;
    }
    case BodyPart::Foot: {
      const f32 radius = 0.04f * unit;
      const auto toe = std::ranges::find(skeleton.parent_indices, static_cast<i32>(j));
      const glm::vec3 tip =
          toe != skeleton.parent_indices.end()
              ? body.positions[static_cast<size_t>(toe - skeleton.parent_indices.begin())]
              : at + front * (0.16f * unit) - up * (0.07f * unit);
      Fit(bone, at - front * radius, tip + front * (0.05f * unit) + up * radius, radius);
      bone.mass = 0.0145f;
      Ball(bone, 0.6f, 0.3f);
      break;
    }
    case BodyPart::Shoulder: /* moves with the chest */
    case BodyPart::None:
      continue;
    }
    for (i32 parent = skeleton.parent_indices[j]; parent >= 0 && bone.parent < 0;
         parent = skeleton.parent_indices[static_cast<u32>(parent)])
      bone.parent = bone_of[static_cast<u32>(parent)];
    bone_of[j] = static_cast<i32>(bones.size());
    bones.push_back(bone);
  }

  f32 total = 0.0f;
  for (const RagdollBone &bone : bones)
    total += bone.mass;
  for (RagdollBone &bone : bones)
    bone.mass *= std::max(mass, 0.1f) / total;
  return bones;
}

} /* namespace mosaic::anim_physics */
