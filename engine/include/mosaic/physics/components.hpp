#pragma once

// Physics-owned components: colliders, rigidbodies, constraints/joints,
// in-memory collision geometry, fixed-step interpolation, and the kinematic
// character controller. Bodies and joints are synchronized lazily by
// physics_system during StepSimulation.

#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/reflect.hpp>
#include <mosaic/ecs/ecs.hpp>
#include <mosaic/math/math.hpp>

namespace mosaic::ecs {

enum class ColliderShape : u8 {
  Box = 0,
  Sphere = 1,
  Capsule = 2,
  Cylinder = 3,
  /// Cooked from the entity's MeshColliderComponent vertices.
  ConvexHull = 4,
  /// Triangle mesh from MeshColliderComponent; static bodies only.
  Mesh = 5,
  /// Boxes, triangle mesh or hull from a MeshColliderComponent on the same entity.
  InMemory = 6,
};

enum class MotionType : u8 {
  Static = 0,
  Kinematic = 1,
  Dynamic = 2,
};

/// Collision shape. Lengths are metres in unscaled local space; edits take effect only when the
/// body is registered again.
struct ColliderComponent {
  ColliderShape shape = ColliderShape::Box;
  glm::vec3 half_extents = {0.5f, 0.5f, 0.5f};
  f32 radius = 0.5f;
  f32 half_height = 1.0f;
  f32 restitution = 0.0f;
  f32 friction = 0.5f;
  u8 layer = 0; // 0 = auto (World for Static, Default for Dynamic)
  /// Reports TriggerEvents instead of colliding.
  bool is_trigger = false;
  /// Bodies with the same non-zero group do not collide with each other, such as the parts of one
  /// vehicle or ragdoll.
  u32 collision_group = 0u;
  /// Local placement of the shape (so a collider fits a model without re-centering the mesh).
  /// offset is scaled by Transform::scale at cook time; edits to either take effect when the body
  /// re-registers (next play / ResetWorld).
  glm::vec3 offset = {0.0f, 0.0f, 0.0f};
  glm::vec3 rotation_euler = {0.0f, 0.0f, 0.0f}; // radians
};

} // namespace mosaic::ecs

MOSAIC_REFLECT_ENUM(::mosaic::ecs::ColliderShape, Box, Sphere, Capsule, Cylinder, ConvexHull, Mesh,
                    InMemory)
MOSAIC_REFLECT_ENUM(::mosaic::ecs::MotionType, Static, Kinematic, Dynamic)

MOSAIC_REFLECT_BEGIN(::mosaic::ecs::ColliderComponent)
MOSAIC_REFLECT_FIELD(shape)
MOSAIC_REFLECT_FIELD_META(half_extents, .unit = "m", .min = 0.0)
MOSAIC_REFLECT_FIELD_META(radius, .unit = "m", .min = 0.0)
MOSAIC_REFLECT_FIELD_META(half_height, .unit = "m", .min = 0.0)
MOSAIC_REFLECT_FIELD_META(restitution, .min = 0.0, .max = 1.0)
MOSAIC_REFLECT_FIELD_META(friction, .min = 0.0)
MOSAIC_REFLECT_FIELD(layer)
MOSAIC_REFLECT_FIELD(is_trigger)
MOSAIC_REFLECT_FIELD(collision_group)
MOSAIC_REFLECT_FIELD_META(offset, .unit = "m")
MOSAIC_REFLECT_FIELD_AS(rotation_euler, Angle)
MOSAIC_REFLECT_END()

namespace mosaic::ecs {

// Around the struct too: GCC and older Clang warn in the constructors that it gets implicitly.
MOSAIC_ALLOW_DEPRECATED_BEGIN
/// An entity with this and a ColliderComponent gets a body at the next step, unless it has a
/// CharacterControllerComponent. mass (kg) applies to dynamic bodies; non-positive values mean 1.
struct RigidbodyComponent {
  MotionType motion_type = MotionType::Dynamic;
  f32 mass = 1.0f;
  f32 gravity_factor = 1.0f;
  /// Share of the velocity lost per second, as air or water would take it. Takes effect when the
  /// body is registered.
  f32 linear_damping = 0.05f;
  f32 angular_damping = 0.05f;
  [[deprecated("set ColliderComponent::is_trigger")]] bool is_sensor = false;
  bool ccd = false;
  bool enhanced_internal_edge_removal = true;
  /// Runtime: owned by the physics scene, ~0 while unregistered. Resetting it recreates the body.
  u32 body_id = ~0u;
};

} // namespace mosaic::ecs

MOSAIC_REFLECT_BEGIN(::mosaic::ecs::RigidbodyComponent)
MOSAIC_REFLECT_FIELD(motion_type)
MOSAIC_REFLECT_FIELD_META(mass, .unit = "kg", .min = 0.0)
MOSAIC_REFLECT_FIELD(gravity_factor)
MOSAIC_REFLECT_FIELD_META(linear_damping, .unit = "1/s", .min = 0.0)
MOSAIC_REFLECT_FIELD_META(angular_damping, .unit = "1/s", .min = 0.0)
MOSAIC_REFLECT_FIELD_META(is_sensor, .label = "Is Sensor (deprecated)",
                          .tooltip = "Use Is Trigger of the collider")
MOSAIC_REFLECT_FIELD(ccd)
MOSAIC_REFLECT_FIELD(enhanced_internal_edge_removal)
MOSAIC_REFLECT_END()
MOSAIC_ALLOW_DEPRECATED_END

namespace mosaic::ecs {

enum class JointType : u8 {
  Fixed = 0u,
  Hinge = 1u,
  Distance = 2u,
  Point = 3u,
  /// Moves along hinge_axis without turning.
  Slider = 4u,
  /// Ball joint that swings within a cone around hinge_axis and twists about it, like a shoulder.
  SwingTwist = 5u,
};

enum class JointMotor : u8 {
  Off = 0u,
  /// Drives at motor_target per second.
  Velocity = 1u,
  /// Drives to motor_target, or to motor_rotation for a SwingTwist joint, like a damped spring.
  Position = 2u,
};

/// Constraint between this entity's body and `connected_entity`'s, or the world when that is
/// invalid. anchor_a is in this body's space; anchor_b is in the other body's space, or in world
/// space for a world joint. Angles and slider positions are those of the connected body (or the
/// world) seen from this one. Changing the motor, the friction or break_force keeps the joint as it
/// is; any other change makes it again.
struct JointComponent {
  JointType type = JointType::Fixed;
  ecs::Entity connected_entity = ecs::InvalidEntity;
  glm::vec3 anchor_a{0.0f};
  glm::vec3 anchor_b{0.0f};
  glm::vec3 hinge_axis{0.0f, 1.0f, 0.0f};
  bool enable_limits = false;
  /// Radians for Hinge and the twist of SwingTwist, metres for Distance and Slider. Zero must lie
  /// within them, except for Distance.
  f32 min_limit = -3.14159265f;
  f32 max_limit = 3.14159265f;
  /// SwingTwist: half-angle of the cone in radians, used with enable_limits.
  f32 swing_limit = 0.78539816f;
  /// Rotation of the connected body in this body's space at which every angle is zero. Without
  /// use_rest_rotation it is the one at the moment the joint is made.
  bool use_rest_rotation = false;
  glm::quat rest_rotation{1.0f, 0.0f, 0.0f, 0.0f};
  /// For Hinge, Slider and SwingTwist, as are the motor's settings below.
  JointMotor motor = JointMotor::Off;
  /// Radians or metres, or either per second for a Velocity motor. Unused by SwingTwist.
  f32 motor_target = 0.0f;
  /// SwingTwist: wanted rotation of the connected body in this body's space.
  glm::quat motor_rotation{1.0f, 0.0f, 0.0f, 0.0f};
  /// Stiffness of a Position motor as the frequency of its spring, and its damping, where 1 stops
  /// without overshooting.
  f32 motor_frequency = 2.0f;
  f32 motor_damping = 1.0f;
  /// The most the motor may push, in N for Slider and N m otherwise.
  f32 motor_max_force = 1000.0f;
  /// Resistance while the motor is off, in N for Slider and N m for Hinge and SwingTwist.
  f32 friction = 0.0f;
  /// Pull in N that breaks the joint, which clears `enabled`. 0 never breaks.
  f32 break_force = 0.0f;
  bool enabled = true;
};

} // namespace mosaic::ecs

MOSAIC_REFLECT_ENUM(::mosaic::ecs::JointType, Fixed, Hinge, Distance, Point, Slider, SwingTwist)
MOSAIC_REFLECT_ENUM(::mosaic::ecs::JointMotor, Off, Velocity, Position)

MOSAIC_REFLECT_BEGIN(::mosaic::ecs::JointComponent)
MOSAIC_REFLECT_FIELD(type)
MOSAIC_REFLECT_FIELD(connected_entity)
MOSAIC_REFLECT_FIELD(anchor_a)
MOSAIC_REFLECT_FIELD(anchor_b)
MOSAIC_REFLECT_FIELD(hinge_axis)
MOSAIC_REFLECT_FIELD(enable_limits)
MOSAIC_REFLECT_FIELD(min_limit)
MOSAIC_REFLECT_FIELD(max_limit)
MOSAIC_REFLECT_FIELD_META(swing_limit, .hint = FieldHint::Angle, .min = 0.0,
                          .max = glm::radians(180.0))
MOSAIC_REFLECT_FIELD(use_rest_rotation)
MOSAIC_REFLECT_FIELD(rest_rotation)
MOSAIC_REFLECT_FIELD(motor)
MOSAIC_REFLECT_FIELD(motor_target)
MOSAIC_REFLECT_FIELD(motor_rotation)
MOSAIC_REFLECT_FIELD_META(motor_frequency, .unit = "Hz", .min = 0.0)
MOSAIC_REFLECT_FIELD_META(motor_damping, .min = 0.0)
MOSAIC_REFLECT_FIELD_META(motor_max_force, .min = 0.0)
MOSAIC_REFLECT_FIELD_META(friction, .min = 0.0)
MOSAIC_REFLECT_FIELD_META(break_force, .unit = "N", .min = 0.0)
MOSAIC_REFLECT_FIELD(enabled)
MOSAIC_REFLECT_END()

namespace mosaic::ecs {

/// In-memory collision geometry, cooked into a Jolt shape by the physics system. Pair with a
/// ColliderComponent whose shape == ColliderShape::InMemory. Lets any game build a collider for
/// procedurally generated geometry (voxel greedy mesh, marching cubes, runtime meshes) without a
/// .gmesh cache file - the engine attaches no meaning to the data. Scenes and world blobs keep the
/// geometry; games that rebuild it can remove the component before saving. Provide EITHER a
/// compound box list (cheap & robust, ideal for blocky/voxel data) OR a triangle mesh / convex
/// hull. Boxes take precedence when both are present; a triangle mesh forces a Static body (Jolt
/// requirement), boxes may be dynamic.
struct MeshColliderComponent {
  /// Compound of axis-aligned boxes in entity-local space (scaled by Transform at cook).
  std::vector<glm::vec3> box_centers;
  std::vector<glm::vec3> box_half_extents; // parallel to box_centers
  /// Triangle-mesh / convex-hull point cloud (entity-local).
  std::vector<glm::vec3> vertices;
  std::vector<u32> indices; // 3 per triangle; unused for convex hull
  bool convex = false;      // cook `vertices` as a convex hull
};

} // namespace mosaic::ecs

MOSAIC_REFLECT_BEGIN(::mosaic::ecs::MeshColliderComponent)
MOSAIC_REFLECT_FIELD_META(box_centers, .unit = "m")
MOSAIC_REFLECT_FIELD_META(box_half_extents, .unit = "m")
MOSAIC_REFLECT_FIELD_META(vertices, .unit = "m")
MOSAIC_REFLECT_FIELD(indices)
MOSAIC_REFLECT_FIELD(convex)
MOSAIC_REFLECT_END()

namespace mosaic::ecs {

/// Runtime-only fixed-step pose history, added by the physics scene and blended by
/// ApplyTransformInterpolation. Never serialized.
struct PhysicsInterpolationComponent {
  glm::vec3 prev_pos = {0.0f, 0.0f, 0.0f};
  glm::vec3 curr_pos = {0.0f, 0.0f, 0.0f};
  glm::quat prev_rot = {1.0f, 0.0f, 0.0f, 0.0f};
  glm::quat curr_rot = {1.0f, 0.0f, 0.0f, 0.0f};
  bool valid = false;        // false -> snap to curr, no blending
  bool interpolated = false; // true when ApplyTransformInterpolation wrote a blended pose
};

/// Capsule character moved by UpdateCharacters. Gameplay drives `velocity` (m/s; y is integrated
/// with gravity) and may add `root_motion_velocity`, which is consumed by each update.
struct CharacterControllerComponent {
  /// False takes the capsule out of the simulation and leaves the entity where it is. Setting it
  /// again puts the capsule at the entity's pose, with its velocity.
  bool enabled = true;
  f32 radius = 0.3f;
  f32 half_height = 0.6f;
  f32 max_slope = 0.87266463f; // steepest walkable incline, radians (50 deg)
  f32 step_height = 0.4f;
  f32 gravity_factor = 1.0f;
  u8 layer = 1;
  /// Capsule-center offset from the entity origin ("feet at origin" fitting). Baked into the
  /// character shape; takes effect on (re)creation.
  glm::vec3 offset = {0.0f, 0.0f, 0.0f};
  f32 crouch_half_height = 0.45f;
  f32 coyote_time = 0.12f;
  bool enhanced_internal_edge_removal = true;
  // Runtime
  glm::vec3 velocity = {0.0f, 0.0f, 0.0f};
  glm::vec3 root_motion_velocity = {0.0f, 0.0f, 0.0f};
  glm::vec3 ground_normal = {0.0f, 1.0f, 0.0f};
  glm::vec3 ground_velocity = {0.0f, 0.0f, 0.0f};
  f32 coyote_timer = 0.0f;
  bool want_crouch = false;
  bool is_crouching = false;
  bool grounded = false;
  u32 character_id = ~0u; // Index into physics character pool
};

} // namespace mosaic::ecs

MOSAIC_REFLECT_BEGIN(::mosaic::ecs::CharacterControllerComponent)
MOSAIC_REFLECT_FIELD(enabled)
MOSAIC_REFLECT_FIELD_META(radius, .unit = "m", .min = 0.0)
MOSAIC_REFLECT_FIELD_META(half_height, .unit = "m", .min = 0.0)
MOSAIC_REFLECT_FIELD_META(max_slope, .hint = FieldHint::Angle, .min = 0.0,
                          .max = glm::radians(90.0))
MOSAIC_REFLECT_FIELD_META(step_height, .unit = "m", .min = 0.0)
MOSAIC_REFLECT_FIELD(gravity_factor)
MOSAIC_REFLECT_FIELD(layer)
MOSAIC_REFLECT_FIELD_META(offset, .unit = "m")
MOSAIC_REFLECT_FIELD_META(crouch_half_height, .unit = "m", .min = 0.0)
MOSAIC_REFLECT_FIELD_META(coyote_time, .unit = "s", .min = 0.0)
MOSAIC_REFLECT_FIELD(enhanced_internal_edge_removal)
MOSAIC_REFLECT_END()
