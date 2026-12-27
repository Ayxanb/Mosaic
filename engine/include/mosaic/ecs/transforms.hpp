#pragma once

#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/system.hpp>

namespace mosaic::world {

/// Recomputes WorldTransformComponent from TransformComponent through the hierarchy for entities
/// whose transform is dirty or whose parent moved, and clears the dirty flags. `frame_index` must
/// differ between updates. With `capture_previous`, prev_world first takes the old world matrix;
/// pass it once per frame so later propagation keeps that history. Entities deeper than
/// HierarchyCache::MAX_DEPTH keep stale transforms. Uses the job system and needs exclusive access
/// to `world`.
MOSAIC_ECS_API void UpdateTransforms(ecs::World &world, u64 frame_index,
                                     bool capture_previous = true);
/// Splits an affine matrix into translation, rotation and scale. Shear is discarded and a mirrored
/// basis is expressed as a negative x scale.
MOSAIC_ECS_API void DecomposeTRS(const glm::mat4 &matrix, glm::vec3 &position, glm::quat &rotation,
                                 glm::vec3 &scale) noexcept;
/// World-space position and rotation composed from the current local transforms, so it does not lag
/// behind UpdateTransforms(). False for an entity without any transform or a chain too deep for the
/// hierarchy cache; the outputs are then unchanged.
[[nodiscard]] MOSAIC_ECS_API bool GetWorldPose(ecs::World &world, ecs::Entity entity,
                                               glm::vec3 &position, glm::quat &rotation);
/// Writes the local transform that yields the given world pose, using the parent's last computed
/// WorldTransformComponent, and marks it dirty. No-op without a TransformComponent.
MOSAIC_ECS_API void SetWorldPose(ecs::World &world, ecs::Entity entity, const glm::vec3 &position,
                                 const glm::quat &rotation);

/// Runs UpdateTransforms() in the Update phase with SystemContext::frame.
struct MOSAIC_ECS_API TransformSystem final : ecs::System {
  ecs::SystemDescription Describe() const override;
  void Execute(ecs::SystemContext &context) override;
};

} // namespace mosaic::world
