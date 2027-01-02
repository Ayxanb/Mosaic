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
};

/// Constraint between this entity's body and `connected_entity`'s, or the world when that is
/// invalid. anchor_a is in this body's space; anchor_b is in the other body's space, or in world
/// space for a world joint.
struct JointComponent {
  JointType type = JointType::Fixed;
  ecs::Entity connected_entity = ecs::InvalidEntity;
  glm::vec3 anchor_a{0.0f};
  glm::vec3 anchor_b{0.0f};
  glm::vec3 hinge_axis{0.0f, 1.0f, 0.0f};
  bool enable_limits = false;
  f32 min_limit = -3.14159265f; // radians for Hinge, metres for Distance
  f32 max_limit = 3.14159265f;
  bool enabled = true;
};

} // namespace mosaic::ecs

MOSAIC_REFLECT_ENUM(::mosaic::ecs::JointType, Fixed, Hinge, Distance, Point)

MOSAIC_REFLECT_BEGIN(::mosaic::ecs::JointComponent)
MOSAIC_REFLECT_FIELD(type)
MOSAIC_REFLECT_FIELD(connected_entity)
MOSAIC_REFLECT_FIELD(anchor_a)
MOSAIC_REFLECT_FIELD(anchor_b)
MOSAIC_REFLECT_FIELD(hinge_axis)
MOSAIC_REFLECT_FIELD(enable_limits)
MOSAIC_REFLECT_FIELD(min_limit)
MOSAIC_REFLECT_FIELD(max_limit)
MOSAIC_REFLECT_FIELD(enabled)
MOSAIC_REFLECT_END()

namespace mosaic::ecs {

/// In-memory collision geometry, cooked into a Jolt shape by the physics system. Pair with a
/// ColliderComponent whose shape == ColliderShape::InMemory. Lets any game build a collider for
/// procedurally generated geometry (voxel greedy mesh, marching cubes, runtime meshes) without a
/// .gmesh cache file - the engine attaches no meaning to the data. Scenes and world blobs keep the
/// geometry; games that rebuild it can remove the component before saving. Provide EITHER a
/// compound box list (cheap, suits blocky and voxel data) OR a triangle mesh / convex
/// hull. Boxes take precedence when both are present; a triangle mesh forces a Static body (Jolt
/// requirement), boxes may be dynamic. A body without usable geometry takes no part in the
/// simulation until Scene::QueueColliderUpdate gives it some.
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
