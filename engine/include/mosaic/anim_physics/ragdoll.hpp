#pragma once

// Ragdolls: a skeleton whose joints are moved by physics bodies instead of by
// its animation. Limp ones fall as they are; powered ones still try to hold the
// animated pose, for hits and stumbling. Switching one off blends back.

#include <mosaic/animation/pose.hpp>
#include <mosaic/assets/skeleton.hpp>
#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/base/reflect.hpp>
#include <mosaic/ecs/ecs.hpp>
#include <mosaic/ecs/system.hpp>
#include <mosaic/physics/components.hpp>

#include <glm/glm.hpp>

#include <vector>

namespace mosaic::physics {
class Scene;
} // namespace mosaic::physics

namespace mosaic::anim_physics {

/// One capsule of a ragdoll and how it hangs on the one before it. Positions, directions and
/// lengths are those of the mesh in its bind pose.
struct RagdollBone {
  /// The skeleton joint that the capsule moves. It also turns around that joint.
  u32 joint = 0u;
  /// Index of the bone that it hangs on, which must come earlier, or -1 for the first one.
  i32 parent = -1;
  /// Ends of the capsule's axis.
  glm::vec3 start{0.0f};
  glm::vec3 end{0.0f, 0.1f, 0.0f};
  f32 radius = 0.05f;
  f32 mass = 1.0f; ///< kg
  /// SwingTwist for a ball joint such as a shoulder, or Hinge for one such as a knee.
  ecs::JointType type = ecs::JointType::SwingTwist;
  /// Hinge: the bone turns about this axis, in the positive sense when it bends.
  glm::vec3 axis{1.0f, 0.0f, 0.0f};
  /// SwingTwist: direction of the bone in the middle of its range. Zero takes the bind pose.
  glm::vec3 center{0.0f};
  /// Radians: the bend of a Hinge or the twist of a SwingTwist, both 0 in the bind pose.
  f32 min_limit = -0.3f;
  f32 max_limit = 0.3f;
  f32 swing_limit = 0.8f; ///< SwingTwist: radians to every side of `center`.
};

/// Bones for a body with two legs and arms, found by ClassifyJoint, with human proportions and
/// limits. `mass` is that of the whole body in kg. Missing parts are left out; InvalidArgument
/// without a pelvis or two legs.
[[nodiscard]] MOSAIC_ANIM_PHYSICS_API Result<std::vector<RagdollBone>>
MakeHumanoidRagdoll(const assets::SkeletonAsset &skeleton, f32 mass);

} // namespace mosaic::anim_physics

namespace mosaic::ecs {

enum class RagdollMode : u8 {
  Off = 0,
  Limp = 1,
  /// Motors in the joints drive to the animated pose. Nothing keeps the body upright.
  Powered = 2,
};

/// Lets physics move the joints of an entity that has a SkeletonComponent and an AnimatorComponent.
/// While it is on, the CharacterControllerComponent is switched off and the entity moves so that
/// the origin of its mesh is on the ground below the pelvis. The mesh must be scaled evenly. Parts
/// of one ragdoll do not collide with each other, nor with a Rigidbody of the entity whose collider
/// has a collision_group. Switch it off before removing it.
struct RagdollComponent {
  RagdollMode mode = RagdollMode::Off;
  /// Mass in kg of a ragdoll without `bones`.
  f32 mass = 75.0f;
  /// Powered: how fast the joints reach the animated pose, as the frequency of a spring.
  f32 stiffness = 4.0f;
  /// Powered: the most torque of a joint, in N m for each kg of the whole body.
  f32 strength = 3.0f;
  /// Limp: resistance of a joint, in N m for each kg of the whole body.
  f32 friction = 0.03f;
  /// Seconds in which the pose returns to the animation after Off.
  f32 blend_out = 0.3f;
  /// Physics layer of the parts; 0 is the default moving layer.
  u8 layer = 0u;

  /// Not saved: bodies to use instead of those of MakeHumanoidRagdoll, which fills this when it is
  /// empty.
  std::vector<anim_physics::RagdollBone> bones;
  /// Added to the velocity of every part at the start, such as the push of an explosion. Used once.
  glm::vec3 launch_velocity{0.0f};

  /// Runtime (not serialized).
  std::vector<ecs::Entity> parts; ///< Bodies in the order of `bones`, while it is on.
  f32 blend_time = 0.0f;
  bool failed = false; ///< No bodies fit this skeleton. Clear it to try again.
  u64 bones_for =
      0u; ///< Hash of the skeleton for which `bones` were made; 0 for bones of your own.
  /// Saved: the character controller was switched off by the ragdoll, and Off switches it on again.
  bool character_off = false;
};

/// On every body of a ragdoll. Its entity also has a transform, a collider and a rigidbody.
struct RagdollPartComponent {
  ecs::Entity owner = ecs::InvalidEntity;
  u32 bone = 0u; ///< Index into RagdollComponent::bones.

  /// Runtime (not serialized): motion to start with, once the body exists.
  glm::vec3 velocity{0.0f};
  glm::vec3 spin{0.0f};
  bool started = false;
};

} // namespace mosaic::ecs

MOSAIC_REFLECT_ENUM(::mosaic::ecs::RagdollMode, Off, Limp, Powered)

MOSAIC_REFLECT_BEGIN(::mosaic::ecs::RagdollComponent)
MOSAIC_REFLECT_FIELD(mode)
MOSAIC_REFLECT_FIELD_META(mass, .unit = "kg", .min = 0.0)
MOSAIC_REFLECT_FIELD_META(stiffness, .unit = "Hz", .min = 0.0)
MOSAIC_REFLECT_FIELD_META(strength, .min = 0.0)
MOSAIC_REFLECT_FIELD_META(friction, .min = 0.0)
MOSAIC_REFLECT_FIELD_META(blend_out, .unit = "s", .min = 0.0)
MOSAIC_REFLECT_FIELD(layer)
MOSAIC_REFLECT_FIELD_META(character_off,
                          .tooltip = "Set by the ragdoll while it replaces the character")
MOSAIC_REFLECT_END()

MOSAIC_REFLECT_BEGIN(::mosaic::ecs::RagdollPartComponent)
MOSAIC_REFLECT_FIELD(owner)
MOSAIC_REFLECT_FIELD(bone)
MOSAIC_REFLECT_END()

namespace mosaic::anim_physics {

/// Starts, moves and ends ragdolls. RagdollSystem calls this once per fixed step, after the
/// animation and the physics of that step.
MOSAIC_ANIM_PHYSICS_API void UpdateRagdolls(ecs::World &world, physics::Scene &scene, f32 dt);

/// PostUpdate-phase system running UpdateRagdolls with the physics::Scene resource.
struct MOSAIC_ANIM_PHYSICS_API RagdollSystem final : ecs::System {
  ecs::SystemDescription Describe() const override;
  void Execute(ecs::SystemContext &ctx) override;
};

} // namespace mosaic::anim_physics
