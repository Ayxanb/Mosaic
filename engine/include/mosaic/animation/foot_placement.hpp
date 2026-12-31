#pragma once

// Puts the feet of an animated character on uneven ground. Clips are made for a
// flat floor; on stairs and slopes one foot would hang in the air and the other
// sink in. The solver asks the world for the ground under each foot, moves the
// foot by the height difference, lowers the pelvis so that the lower leg
// reaches, turns the sole along the slope and holds a standing foot in place.

#include <mosaic/animation/humanoid.hpp>
#include <mosaic/animation/ik.hpp>
#include <mosaic/animation/pose.hpp>
#include <mosaic/assets/skeleton.hpp>
#include <mosaic/base/defines.hpp>
#include <mosaic/base/reflect.hpp>
#include <mosaic/ecs/ecs.hpp>

#include <glm/glm.hpp>

namespace mosaic::ecs {
class World;
} // namespace mosaic::ecs

namespace mosaic::animation {

struct GroundHit {
  glm::vec3 point{0.0f};
  glm::vec3 normal{0.0f, 1.0f, 0.0f};
  glm::vec3 velocity{0.0f}; ///< Of the ground at that point, for lifts and other moving ground.
};

/// Finds the ground for foot placement, in world space. Called from UpdateAnimation on its thread.
/// The scheduler does not know what `cast` reads: order a system of the Update phase that writes
/// it, such as one that moves characters, before or after "mosaic.animation.animator". The
/// anim_physics module provides one over the physics scene; a game with ground of its own, such as
/// a height map, provides this resource before that module is activated.
struct GroundQuery {
  /// First hit straight down from `origin` within `distance`, leaving out `character` itself. False
  /// without ground, and while the character is in the air.
  bool (*cast)(const void *context, const ecs::World &world, ecs::Entity character,
               const glm::vec3 &origin, f32 distance, GroundHit &hit) = nullptr;
  const void *context = nullptr;
};

/// Runtime state of one foot.
struct FootState {
  f32 offset = 0.0f; ///< Smoothed height of the ground above the animated floor, in world units.
  glm::vec3 normal{0.0f, 1.0f, 0.0f};
  glm::vec3 lock_position{0.0f}; ///< World position in which the foot stands.
  f32 lock_weight = 0.0f;
  bool locked = false;
  glm::vec3 last_position{0.0f}; ///< Animated world position in the last update.
  glm::vec3 ground_velocity{0.0f};
};

} // namespace mosaic::animation

namespace mosaic::ecs {

/// Adapts the legs of an entity with a SkeletonComponent to the ground below it, after its graph,
/// clip and montages. The origin of the mesh is the floor that the clips were made for. Lengths are
/// in world units, normally metres.
struct FootPlacementComponent {
  bool enabled = true;
  /// 0 keeps the animated pose and 1 follows the ground.
  f32 weight = 1.0f;
  /// How far above and below the origin of the mesh the ground is looked for. The step height of
  /// the character is a good value.
  f32 reach = 0.45f;
  /// The steepest ground, in radians, that a sole follows.
  f32 max_slope = 0.7f;
  /// Seconds in which feet and pelvis cover about two thirds of a change in height.
  f32 smoothing = 0.06f;
  /// Holds a standing foot in place until the animation takes it further away than this. 0 lets it
  /// slide.
  f32 lock_distance = 0.12f;

  /// Runtime (not serialized).
  f32 blend = 0.0f;
  f32 pelvis_offset = 0.0f;
  animation::FootState feet[2];
  animation::LegJoints legs[2];
  const void *legs_of = nullptr; ///< Joint names in which `legs` were found, and their number.
  u32 legs_of_count = 0u;
  bool started = false;
};

} // namespace mosaic::ecs

MOSAIC_REFLECT_BEGIN(::mosaic::ecs::FootPlacementComponent)
MOSAIC_REFLECT_FIELD(enabled)
MOSAIC_REFLECT_FIELD_META(weight, .min = 0.0, .max = 1.0)
MOSAIC_REFLECT_FIELD_META(reach, .unit = "m", .min = 0.0)
MOSAIC_REFLECT_FIELD_META(max_slope, .hint = FieldHint::Angle, .min = 0.0, .max = 1.5)
MOSAIC_REFLECT_FIELD_META(smoothing, .unit = "s", .min = 0.0)
MOSAIC_REFLECT_FIELD_META(lock_distance, .unit = "m", .min = 0.0)
MOSAIC_REFLECT_END()

namespace mosaic::animation {

/// Adapts `pose` (local space) to the ground. `mesh_to_world` places the skeleton in the world.
/// UpdateAnimation calls this; call it yourself only for a pose that you evaluate on your own. A
/// skeleton in which FindLegs finds no leg keeps its pose.
MOSAIC_ANIMATION_API void SolveFootPlacement(const assets::SkeletonAsset &skeleton, Pose &pose,
                                             const glm::mat4 &mesh_to_world,
                                             const GroundQuery &ground, const ecs::World &world,
                                             ecs::Entity entity,
                                             ecs::FootPlacementComponent &placement, f32 dt,
                                             IkWorkspace *workspace = nullptr);

} // namespace mosaic::animation
