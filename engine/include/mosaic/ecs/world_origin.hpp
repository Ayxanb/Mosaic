#pragma once

// Moving the origin of a world's coordinates, so that f32 positions stay precise far away from
// where the world began.

#include <optional>
#include <span>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/export.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/math/math.hpp>

namespace mosaic::world {

namespace detail {

/// Moves whole trees of entities without marking their transforms changed: the world matrices of
/// all `entities`, and the local transforms of those without a parent.
MOSAIC_ECS_API void TranslateTrees(ecs::World &world, std::span<const ecs::Entity> entities,
                                   glm::vec3 offset);

} // namespace detail

/// Moves the origin of the world's coordinates by `offset`, metres in those coordinates: every root
/// TransformComponent and every WorldTransformComponent moves by -offset, and World::Origin() by
/// +offset, so everything keeps its absolute position. An f32 resolves about 0.5 mm at 4 km from
/// the origin and 8 mm at 100 km, so call it with the position of the camera or the player once
/// that is a few kilometres away. Round `offset` to whole metres, and what comes closer to the
/// origin moves without any rounding error.
///
/// The transforms do not count as changed. Engine systems that remember positions, such as
/// navigation, audio and the renderer, compare World::Origin() with the one they saw last and
/// follow. Physics bodies do not follow yet, so do not shift a world that simulates any. Positions
/// in components and variables of the game are the game's to move, for which
/// OriginTracker is there, or to keep in absolute coordinates.
///
/// The cost grows with everything the world holds, bodies included, so do it rarely. Call it
/// between frames, not inside a fixed step or a system.
MOSAIC_ECS_API void ShiftOrigin(ecs::World &world, glm::vec3 offset);

/// For code that keeps positions between frames.
class OriginTracker {
public:
  /// How far the origin has moved since the last call: subtract it from every position kept since
  /// then. Zero for the first call.
  [[nodiscard]] glm::vec3 Moved(const ecs::World &world) noexcept {
    const glm::dvec3 before = seen_.value_or(world.Origin());
    seen_ = world.Origin();
    return glm::vec3(world.Origin() - before);
  }

private:
  std::optional<glm::dvec3> seen_{};
};

/// The absolute position of a point given in the world's coordinates.
[[nodiscard]] inline glm::dvec3 ToAbsolute(const ecs::World &world,
                                           const glm::vec3 &position) noexcept {
  return world.Origin() + glm::dvec3(position);
}

/// The coordinates in the world of an absolute position.
[[nodiscard]] inline glm::vec3 FromAbsolute(const ecs::World &world,
                                            const glm::dvec3 &position) noexcept {
  return glm::vec3(position - world.Origin());
}

} // namespace mosaic::world
