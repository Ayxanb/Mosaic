#include <mosaic/anim_physics/ragdoll.hpp>

#include <mosaic/anim_physics/ground.hpp>
#include <mosaic/animation/components.hpp>
#include <mosaic/animation/foot_placement.hpp>
#include <mosaic/base/hash.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/transforms.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/math/math.hpp>
#include <mosaic/physics/scene.hpp>

#include "anim_physics_log.hpp"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtx/quaternion.hpp> /* glm::rotation */

#include <algorithm>
#include <cmath>
#include <utility>

/* Spaces: a palette matrix takes the mesh from its bind pose to its present pose, both in mesh
   space. A bone's body has its Y axis along the capsule and its origin in the middle of it. */

namespace mosaic::anim_physics {

namespace {

/* A faster change of the pose is a jump to another clip and gives the bodies no speed. */
constexpr f32 kMaxSpin = 30.0f;      /* rad/s */
constexpr f32 kMaxLimbSpeed = 15.0f; /* m/s, relative to the character */
constexpr f32 kSinkSpeed = 3.0f;     /* m/s by which the entity may fall faster than the body */
constexpr u32 kGroupBit = 0x80000000u;

/* Where a bone's body is in the bind pose, in mesh space. */
struct BindFrame {
  glm::vec3 middle{0.0f};
  glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};

  explicit BindFrame(const RagdollBone &bone) : middle(0.5f * (bone.start + bone.end)) {
    const glm::vec3 along = bone.end - bone.start;
    if (glm::length(along) > 1e-6f)
      rotation = glm::rotation(glm::vec3(0.0f, 1.0f, 0.0f), glm::normalize(along));
  }
};

struct BodyPose {
  glm::vec3 position{0.0f};
  glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
};

f32 Scale(const glm::mat4 &m) { return std::cbrt(std::abs(glm::determinant(glm::mat3(m)))); }

/* Pose of a bone's body when the joint has the skinning matrix `skin`. */
BodyPose PoseOf(const BindFrame &bind, const glm::mat4 &mesh_to_world, const glm::mat4 &skin) {
  const glm::mat4 to_world = mesh_to_world * skin;
  return {glm::vec3(to_world * glm::vec4(bind.middle, 1.0f)),
          glm::normalize(math::RotationFromMat3(glm::mat3(to_world)) * bind.rotation)};
}

/* The inverse of PoseOf, for a mesh that is drawn at `scale`. */
glm::mat4 SkinOf(const BindFrame &bind, const glm::mat4 &world_to_mesh, const BodyPose &pose,
                 f32 scale) {
  const glm::mat4 body = glm::translate(glm::mat4(1.0f), pose.position) *
                         glm::mat4_cast(pose.rotation * glm::inverse(bind.rotation));
  return world_to_mesh * glm::scale(body, glm::vec3(scale)) *
         glm::translate(glm::mat4(1.0f), -bind.middle);
}

/* Angle by which `q` turns about the unit vector `axis`, in (-pi, pi]. */
f32 AngleAbout(const glm::quat &q, const glm::vec3 &axis) {
  const f32 angle = 2.0f * std::atan2(glm::dot(glm::vec3(q.x, q.y, q.z), axis), q.w);
  return std::remainder(angle, glm::two_pi<f32>());
}

glm::vec3 Upto(const glm::vec3 &v, f32 max) { return glm::length(v) > max ? glm::vec3(0.0f) : v; }

/* A joint that the animation scales to nothing has no inverse. */
bool HasInverse(const glm::mat4 &m) { return std::abs(glm::determinant(glm::mat3(m))) > 1e-12f; }

u64 HashOf(const assets::SkeletonAsset &skeleton) {
  const auto &binds = skeleton.inverse_bind_matrices;
  return std::max<u64>(base::Fnv1a64Bytes(binds.data(), binds.size() * sizeof(glm::mat4)), 1u);
}

glm::vec3 SpinBetween(const glm::quat &from, const glm::quat &to, f32 dt) {
  glm::quat turn = to * glm::inverse(from);
  if (turn.w < 0.0f)
    turn = -turn;
  const glm::vec3 axis(turn.x, turn.y, turn.z);
  const f32 sine = glm::length(axis);
  if (sine < 1e-5f)
    return glm::vec3(0.0f);
  return Upto(axis * (2.0f * std::atan2(sine, turn.w) / (sine * dt)), kMaxSpin);
}

/* From the present pose: root motion has moved the entity since its world matrix was made. */
glm::mat4 MeshToWorld(ecs::World &world, ecs::Entity entity,
                      const ecs::SkeletonComponent &skeleton) {
  glm::vec3 position(0.0f);
  glm::quat rotation(1.0f, 0.0f, 0.0f, 0.0f);
  if (!world::GetWorldPose(world, entity, position, rotation))
    return skeleton.mesh_to_entity;
  const auto *transform = world.TryGetConst<ecs::WorldTransformComponent>(entity);
  const f32 scale = transform ? Scale(transform->world) : 1.0f;
  return glm::scale(glm::translate(glm::mat4(1.0f), position) * glm::mat4_cast(rotation),
                    glm::vec3(scale)) *
         skeleton.mesh_to_entity;
}

/* The joint that holds a bone to its parent. Angles of a JointComponent are those of the parent
   seen from the bone, so an axis of the bone's own motion is negated. */
ecs::JointComponent MakeJoint(const RagdollBone &bone, const BindFrame &bind,
                              const BindFrame &parent, const glm::vec3 &pivot, f32 scale) {
  const glm::quat to_bone = glm::inverse(bind.rotation);
  const glm::quat to_parent = glm::inverse(parent.rotation);
  ecs::JointComponent joint;
  joint.anchor_a = to_bone * (pivot - bind.middle) * scale;
  joint.anchor_b = to_parent * (pivot - parent.middle) * scale;
  joint.enable_limits = true;
  joint.min_limit = std::min(bone.min_limit, 0.0f);
  joint.max_limit = std::max(bone.max_limit, 0.0f);
  joint.use_rest_rotation = true;
  joint.rest_rotation = to_bone * parent.rotation;
  if (bone.type == ecs::JointType::Hinge) {
    joint.type = ecs::JointType::Hinge;
    joint.hinge_axis = -(to_bone * glm::normalize(bone.axis));
    return joint;
  }
  joint.type = ecs::JointType::SwingTwist;
  joint.hinge_axis = glm::vec3(0.0f, -1.0f, 0.0f);
  joint.swing_limit = bone.swing_limit;
  if (glm::length(bone.center) > 1e-6f) {
    /* Zero is the bone turned from its bind pose to the middle of its range. */
    const glm::quat to_center =
        glm::rotation(bind.rotation * glm::vec3(0.0f, 1.0f, 0.0f), glm::normalize(bone.center));
    joint.rest_rotation = glm::inverse(to_center * bind.rotation) * parent.rotation;
  }
  return joint;
}

/* Widens the limits of `joint` until they hold `relative`, the present rotation of the parent in
   the bone's space, so that an animation beyond them does not start the ragdoll with a jerk. */
void AdmitPose(ecs::JointComponent &joint, const glm::quat &relative) {
  constexpr f32 kMargin = 0.02f;
  const glm::quat turn = relative * glm::inverse(joint.rest_rotation);
  const f32 angle = AngleAbout(turn, joint.hinge_axis);
  joint.min_limit = std::min(joint.min_limit, angle - kMargin);
  joint.max_limit = std::max(joint.max_limit, angle + kMargin);
  const f32 swing =
      std::acos(std::clamp(glm::dot(turn * joint.hinge_axis, joint.hinge_axis), -1.0f, 1.0f));
  joint.swing_limit = std::max(joint.swing_limit, swing + kMargin);
}

/* Whether the bones refer to joints of this skeleton and to earlier bones. */
bool AreValid(const std::vector<RagdollBone> &bones, const ecs::SkeletonComponent &skeleton) {
  const u32 joints = skeleton.skeleton.JointCount();
  for (size_t i = 0u; i < bones.size(); ++i) {
    const RagdollBone &bone = bones[i];
    const bool parent_ok =
        i == 0u ? bone.parent < 0 : bone.parent >= 0 && static_cast<size_t>(bone.parent) < i;
    const bool axis_ok = bone.type != ecs::JointType::Hinge || glm::length(bone.axis) > 1e-6f;
    if (!parent_ok || !axis_ok || bone.joint >= joints || !(bone.radius > 0.0f) ||
        !(bone.mass > 0.0f))
      return false;
  }
  return !bones.empty();
}

/* Creates the bodies in the pose that the entity has now, with the speed that it has now. */
void Start(ecs::World &world, ecs::Entity entity, f32 dt) {
  auto &ragdoll = world.Get<ecs::RagdollComponent>(entity);
  const auto &skeleton = std::as_const(world).Get<ecs::SkeletonComponent>(entity);
  const u32 joint_count = skeleton.skeleton.JointCount();
  if (skeleton.current_palette.size() != joint_count || joint_count == 0u)
    return; /* not posed yet */
  const auto fail = [&](std::string_view reason) {
    MOSAIC_LOG_WARN(logcat::LogAnimPhysics, "Entity {}v{} gets no ragdoll: {}", entity.index,
                    entity.version, reason);
    ragdoll.failed = true;
  };
  const u64 hash = HashOf(skeleton.skeleton);
  if (ragdoll.bones.empty() || (ragdoll.bones_for != 0u && ragdoll.bones_for != hash)) {
    auto bones = MakeHumanoidRagdoll(skeleton.skeleton, ragdoll.mass);
    if (!bones)
      return fail(bones.error().message);
    ragdoll.bones = std::move(*bones);
    ragdoll.bones_for = hash;
  }
  if (!AreValid(ragdoll.bones, skeleton))
    return fail("its bones do not fit the skeleton or are not in order");

  const glm::mat4 mesh_to_world = MeshToWorld(world, entity, skeleton);
  const f32 scale = Scale(mesh_to_world);
  if (!(scale > 1e-6f) || !std::isfinite(scale))
    return fail("its mesh has no size");

  glm::vec3 velocity = ragdoll.launch_velocity;
  ragdoll.launch_velocity = glm::vec3(0.0f);
  if (const auto *moved = world.TryGetConst<ecs::PhysicsInterpolationComponent>(entity);
      moved && moved->valid)
    velocity += (moved->curr_pos - moved->prev_pos) / dt;

  const auto *collider = world.TryGetConst<ecs::ColliderComponent>(entity);
  const u32 group = collider && collider->collision_group != 0u ? collider->collision_group
                                                                : kGroupBit | entity.index;
  const bool has_past = skeleton.prev_palette.size() == joint_count;

  struct Part {
    BodyPose pose;
    ecs::ColliderComponent collider;
    ecs::RigidbodyComponent body;
    ecs::JointComponent joint;
    ecs::RagdollPartComponent part;
  };
  std::vector<Part> parts;
  parts.reserve(ragdoll.bones.size());
  for (u32 i = 0u; i < ragdoll.bones.size(); ++i) {
    const RagdollBone &bone = ragdoll.bones[i];
    const BindFrame bind(bone);
    Part &part = parts.emplace_back();
    part.pose = PoseOf(bind, mesh_to_world, skeleton.current_palette[bone.joint]);

    part.collider.shape = ecs::ColliderShape::Capsule;
    part.collider.radius = bone.radius * scale;
    part.collider.half_height = 0.5f * glm::distance(bone.start, bone.end) * scale;
    part.collider.friction = 0.7f;
    part.collider.layer = ragdoll.layer;
    part.collider.collision_group = group;
    part.body.mass = bone.mass;
    part.body.ccd = true; /* limbs are thin and thrown fast */
    part.body.angular_damping = 0.3f;

    part.part = {.owner = entity, .bone = i, .velocity = velocity};
    if (has_past) {
      const BodyPose past = PoseOf(bind, mesh_to_world, skeleton.prev_palette[bone.joint]);
      part.part.velocity += Upto((part.pose.position - past.position) / dt, kMaxLimbSpeed);
      part.part.spin = SpinBetween(past.rotation, part.pose.rotation, dt);
    }
    if (bone.parent >= 0) {
      const auto parent = static_cast<size_t>(bone.parent);
      const glm::vec3 pivot(glm::inverse(skeleton.skeleton.inverse_bind_matrices[bone.joint])[3]);
      part.joint = MakeJoint(bone, bind, BindFrame(ragdoll.bones[parent]), pivot, scale);
      AdmitPose(part.joint, glm::inverse(part.pose.rotation) * parts[parent].pose.rotation);
    }
  }

  std::vector<ecs::Entity> entities;
  entities.reserve(parts.size());
  for (Part &part : parts) {
    const ecs::Entity body = world.Create();
    ecs::AddTransform(
        world, body,
        ecs::TransformComponent{.rotation = part.pose.rotation, .position = part.pose.position});
    world.Add<ecs::ColliderComponent>(body, part.collider);
    world.Add<ecs::RigidbodyComponent>(body, part.body);
    world.Add<ecs::RagdollPartComponent>(body, part.part);
    if (const i32 parent =
            std::as_const(world).Get<ecs::RagdollComponent>(entity).bones[part.part.bone].parent;
        parent >= 0) {
      part.joint.connected_entity = entities[static_cast<size_t>(parent)];
      world.Add<ecs::JointComponent>(body, part.joint);
    }
    entities.push_back(body);
  }

  auto &started = world.Get<ecs::RagdollComponent>(entity);
  started.parts = std::move(entities);
  started.blend_time = 0.0f;
  if (auto *character = world.TryGet<ecs::CharacterControllerComponent>(entity);
      character && character->enabled) {
    character->enabled = false;
    started.character_off = true;
  }
}

/* Whether every part is still there and belongs to `entity`, unlike in a copy of an entity, and the
   skeleton is still one for these bones. */
bool IsWhole(const ecs::World &world, ecs::Entity entity, const ecs::RagdollComponent &ragdoll,
             const ecs::SkeletonComponent &skeleton) {
  if (ragdoll.parts.size() != ragdoll.bones.size() || !AreValid(ragdoll.bones, skeleton) ||
      (ragdoll.bones_for != 0u && ragdoll.bones_for != HashOf(skeleton.skeleton)))
    return false;
  return std::ranges::all_of(ragdoll.parts, [&](ecs::Entity part) {
    const auto *info = world.TryGetConst<ecs::RagdollPartComponent>(part);
    return info && info->owner == entity && world.Has<ecs::TransformComponent>(part);
  });
}

void Stop(ecs::World &world, ecs::Entity entity, ecs::RagdollComponent &ragdoll) {
  /* Parts that nobody lists are destroyed at the end of the update. */
  ragdoll.parts.clear();
  ragdoll.blend_time = std::max(ragdoll.blend_out, 0.0f);
  if (std::exchange(ragdoll.character_off, false)) {
    if (auto *character = world.TryGet<ecs::CharacterControllerComponent>(entity)) {
      character->enabled = true;
      character->velocity = glm::vec3(0.0f);
    }
  }
}

/* Gives the joints their motors, or their friction when they are limp. */
void Drive(ecs::World &world, const ecs::RagdollComponent &ragdoll,
           const ecs::SkeletonComponent &skeleton, const glm::mat4 &mesh_to_world) {
  f32 mass = 0.0f;
  for (const RagdollBone &bone : ragdoll.bones)
    mass += bone.mass;
  const bool powered = ragdoll.mode == ecs::RagdollMode::Powered;
  std::vector<glm::quat> animated;
  animated.reserve(ragdoll.bones.size());
  for (size_t i = 0u; i < ragdoll.bones.size(); ++i) {
    const RagdollBone &bone = ragdoll.bones[i];
    animated.push_back(
        PoseOf(BindFrame(bone), mesh_to_world, skeleton.current_palette[bone.joint]).rotation);
    auto *joint = world.TryGet<ecs::JointComponent>(ragdoll.parts[i]);
    if (!joint || bone.parent < 0)
      continue;
    joint->motor = powered ? ecs::JointMotor::Position : ecs::JointMotor::Off;
    joint->friction = std::max(ragdoll.friction, 0.0f) * mass;
    if (!powered)
      continue;
    joint->motor_frequency = std::max(ragdoll.stiffness, 0.01f);
    joint->motor_damping = 1.0f;
    joint->motor_max_force = std::max(ragdoll.strength, 0.0f) * mass;
    const glm::quat wanted = glm::inverse(animated[i]) * animated[static_cast<size_t>(bone.parent)];
    joint->motor_rotation = wanted;
    if (joint->type == ecs::JointType::Hinge)
      joint->motor_target =
          std::clamp(AngleAbout(wanted * glm::inverse(joint->rest_rotation), joint->hinge_axis),
                     joint->min_limit, joint->max_limit);
  }
}

/* Moves the entity so that the origin of its mesh is on the ground below the first part. Returns by
   how much. */
glm::vec3 Follow(ecs::World &world, const physics::Scene &scene, ecs::Entity entity,
                 const glm::vec3 &mesh_origin, const glm::vec3 &pelvis, f32 standing_height,
                 f32 max_fall) {
  glm::vec3 position;
  glm::quat rotation;
  if (!world::GetWorldPose(world, entity, position, rotation))
    return glm::vec3(0.0f);
  glm::vec3 floor(pelvis.x, pelvis.y - standing_height, pelvis.z);
  animation::GroundHit ground;
  if (CastToGround(scene, world, entity, pelvis, standing_height, ground))
    floor.y = std::max(floor.y, ground.point.y);
  /* Beyond an edge the ground is suddenly much lower, but the entity must not jump there. */
  floor.y = std::max(floor.y, mesh_origin.y - max_fall);
  const glm::vec3 target = position + (floor - mesh_origin);
  world::SetWorldPose(world, entity, target, rotation);
  if (auto *history = world.TryGet<ecs::PhysicsInterpolationComponent>(entity)) {
    if (!history->valid) {
      history->prev_pos = target;
      history->prev_rot = rotation;
      history->valid = true;
    }
    history->curr_pos = target;
    history->curr_rot = rotation;
    history->interpolated = false;
  }
  return target - position;
}

/* Writes the skinning matrices from the bodies. Joints without one keep their animated place
   relative to the closest joint above them that has one. */
void WritePose(const ecs::World &world, const ecs::RagdollComponent &ragdoll,
               ecs::SkeletonComponent &skeleton, const glm::mat4 &mesh_to_world) {
  const glm::mat4 world_to_mesh = glm::inverse(mesh_to_world);
  const f32 scale = Scale(mesh_to_world);
  auto &palette = skeleton.current_palette;
  std::vector<i32> bone_of(palette.size(), -1);
  for (size_t i = 0u; i < ragdoll.bones.size(); ++i)
    bone_of[ragdoll.bones[i].joint] = static_cast<i32>(i);

  const auto moved = [&](size_t bone, const glm::mat4 &otherwise) {
    const glm::mat4 &animated = palette[ragdoll.bones[bone].joint];
    if (!HasInverse(animated))
      return otherwise;
    const auto &body = *world.TryGetConst<ecs::TransformComponent>(ragdoll.parts[bone]);
    return SkinOf(BindFrame(ragdoll.bones[bone]), world_to_mesh, {body.position, body.rotation},
                  scale) *
           glm::inverse(animated);
  };
  const glm::mat4 root = moved(0u, glm::mat4(1.0f));
  std::vector<glm::mat4> change(palette.size());
  for (size_t j = 0u; j < palette.size(); ++j) {
    const i32 parent = skeleton.skeleton.parent_indices[j];
    change[j] = parent >= 0 ? change[static_cast<size_t>(parent)] : root;
    if (bone_of[j] >= 0)
      change[j] = moved(static_cast<size_t>(bone_of[j]), change[j]);
  }
  for (size_t j = 0u; j < palette.size(); ++j)
    palette[j] = change[j] * palette[j];
}

/* Local transforms of the joints under a palette. */
std::vector<animation::JointTransform> LocalPose(const assets::SkeletonAsset &skeleton,
                                                 const std::vector<glm::mat4> &palette) {
  std::vector<glm::mat4> joints(palette.size());
  std::vector<animation::JointTransform> locals(palette.size());
  for (size_t j = 0u; j < palette.size(); ++j) {
    joints[j] = palette[j] * glm::inverse(skeleton.inverse_bind_matrices[j]);
    const i32 parent = skeleton.parent_indices[j];
    if (parent >= 0 && !HasInverse(joints[static_cast<size_t>(parent)]))
      continue; /* hidden with its parent */
    const glm::mat4 local =
        parent >= 0 ? glm::inverse(joints[static_cast<size_t>(parent)]) * joints[j] : joints[j];
    world::DecomposeTRS(local, locals[j].t, locals[j].r, locals[j].s);
  }
  return locals;
}

/* Leads from the last pose of the ragdoll, which is the previous palette, back to the animation. */
void BlendOut(ecs::RagdollComponent &ragdoll, ecs::SkeletonComponent &skeleton, f32 dt) {
  ragdoll.blend_time -= dt;
  const auto &asset = skeleton.skeleton;
  if (ragdoll.blend_time <= 0.0f || skeleton.prev_palette.size() != asset.JointCount() ||
      skeleton.current_palette.size() != asset.JointCount()) {
    ragdoll.blend_time = 0.0f;
    return;
  }
  /* The share of the way that is left which this step covers; all of it in the last one. */
  const f32 step = std::clamp(dt / (ragdoll.blend_time + dt), 0.0f, 1.0f);
  const auto from = LocalPose(asset, skeleton.prev_palette);
  const auto to = LocalPose(asset, skeleton.current_palette);
  std::vector<glm::mat4> joints(from.size());
  for (size_t j = 0u; j < from.size(); ++j) {
    const animation::JointTransform mixed{glm::mix(from[j].t, to[j].t, step),
                                          glm::slerp(from[j].r, to[j].r, step),
                                          glm::mix(from[j].s, to[j].s, step)};
    const i32 parent = asset.parent_indices[j];
    joints[j] = parent >= 0 ? joints[static_cast<size_t>(parent)] * animation::Compose(mixed)
                            : animation::Compose(mixed);
    skeleton.current_palette[j] = joints[j] * asset.inverse_bind_matrices[j];
  }
}

} /* namespace */

void UpdateRagdolls(ecs::World &world, physics::Scene &scene, f32 dt) {
  if (dt <= 0.0f)
    return;
  /* Bodies are created below, so the entities are listed first. */
  std::vector<ecs::Entity> entities;
  for (auto [e, ragdoll, skeleton] : world.View<ecs::RagdollComponent, ecs::SkeletonComponent>())
    entities.push_back(e);

  for (const ecs::Entity e : entities) {
    auto &ragdoll = world.Get<ecs::RagdollComponent>(e);
    if (ragdoll.mode == ecs::RagdollMode::Off) {
      if (!ragdoll.parts.empty() || ragdoll.character_off)
        Stop(world, e, ragdoll);
      if (ragdoll.blend_time > 0.0f)
        BlendOut(ragdoll, world.Get<ecs::SkeletonComponent>(e), dt);
      continue;
    }
    if (!IsWhole(world, e, ragdoll, *world.TryGetConst<ecs::SkeletonComponent>(e)))
      ragdoll.parts.clear();
    if (ragdoll.parts.empty()) {
      if (ragdoll.blend_time > 0.0f) /* start from the pose that is shown, not from the animation */
        BlendOut(ragdoll, world.Get<ecs::SkeletonComponent>(e), dt);
      if (!ragdoll.failed)
        Start(world, e, dt);
      if (const auto &now = world.Get<ecs::RagdollComponent>(e); !now.parts.empty())
        Drive(world, now, world.Get<ecs::SkeletonComponent>(e),
              MeshToWorld(world, e, world.Get<ecs::SkeletonComponent>(e)));
      continue; /* the bodies are where the animation is */
    }

    auto &skeleton = world.Get<ecs::SkeletonComponent>(e);
    if (skeleton.current_palette.size() != skeleton.skeleton.JointCount())
      continue;
    for (const ecs::Entity part : ragdoll.parts) {
      auto &info = world.Get<ecs::RagdollPartComponent>(part);
      const auto *body = world.TryGetConst<ecs::RigidbodyComponent>(part);
      if (info.started || !body || body->body_id == ~0u)
        continue;
      info.started = true;
      scene.SetLinearVelocity(world, part, info.velocity);
      scene.SetAngularVelocity(world, part, info.spin);
    }
    glm::mat4 mesh_to_world = MeshToWorld(world, e, skeleton);
    Drive(world, ragdoll, skeleton, mesh_to_world);

    const glm::vec3 pelvis =
        world.TryGetConst<ecs::TransformComponent>(ragdoll.parts.front())->position;
    const f32 standing_height =
        std::abs((glm::mat3(mesh_to_world) * BindFrame(ragdoll.bones.front()).middle).y);
    const f32 falling = -scene.LinearVelocity(world, ragdoll.parts.front()).y;
    const f32 max_fall = (std::max(falling, 0.0f) + kSinkSpeed) * dt;
    const glm::vec3 shift =
        Follow(world, scene, e, glm::vec3(mesh_to_world[3]), pelvis, standing_height, max_fall);
    mesh_to_world = glm::translate(glm::mat4(1.0f), shift) * mesh_to_world;
    WritePose(world, ragdoll, skeleton, mesh_to_world);
  }

  std::vector<ecs::Entity> orphans;
  for (auto [e, part] : world.View<ecs::RagdollPartComponent>()) {
    const auto *owner = world.TryGetConst<ecs::RagdollComponent>(part.owner);
    if (!owner || part.bone >= owner->parts.size() || owner->parts[part.bone] != e)
      orphans.push_back(e);
  }
  for (const ecs::Entity e : orphans)
    world.Destroy(e);
}

ecs::SystemDescription RagdollSystem::Describe() const {
  /* Creates and destroys entities, and reads what root motion wrote. */
  return ecs::SystemDescription{
      .name = "mosaic.anim_physics.ragdoll",
      .phase = ecs::SystemPhase::PostUpdate,
      .write_resources = ecs::ResourceIds<physics::Scene>(),
      .exclusive = true,
      .after = {"mosaic.animation.root_motion"},
  };
}

void RagdollSystem::Execute(ecs::SystemContext &ctx) {
  if (auto *scene = ctx.resources.TryGet<physics::Scene>())
    UpdateRagdolls(*ctx.world, *scene, ctx.dt);
}

} /* namespace mosaic::anim_physics */
