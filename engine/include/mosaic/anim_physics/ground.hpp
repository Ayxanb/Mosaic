#pragma once

// Finds the ground below a character in a physics scene.

#include <mosaic/animation/foot_placement.hpp>
#include <mosaic/base/defines.hpp>
#include <mosaic/ecs/ecs.hpp>

#include <glm/glm.hpp>

namespace mosaic::ecs {
class World;
} // namespace mosaic::ecs

namespace mosaic::physics {
class Scene;
} // namespace mosaic::physics

namespace mosaic::anim_physics {

/// First surface straight down from `origin` within `distance`. Leaves out triggers, parts of
/// ragdolls, solid shapes that contain `origin`, and the body of `character`: that of the first
/// entity with a CharacterController or Rigidbody, from `character` upwards.
[[nodiscard]] MOSAIC_ANIM_PHYSICS_API bool
CastToGround(const physics::Scene &scene, const ecs::World &world, ecs::Entity character,
             const glm::vec3 &origin, f32 distance, animation::GroundHit &hit);

/// CastToGround for foot placement. Finds nothing while the character's CharacterController is in
/// the air. `scene` must outlive the query.
[[nodiscard]] MOSAIC_ANIM_PHYSICS_API animation::GroundQuery
MakeGroundQuery(const physics::Scene &scene);

} // namespace mosaic::anim_physics
