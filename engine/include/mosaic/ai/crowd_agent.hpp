#pragma once

// Crowd avoidance and sensory perception components and ECS systems.

#include <functional>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/reflect.hpp>
#include <mosaic/base/export.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/entity.hpp>
#include <mosaic/ecs/system_scheduler.hpp>
#include <mosaic/ecs/world_origin.hpp>
#include <mosaic/math/math.hpp>

namespace mosaic::ai {

/// Returns true when geometry blocks the segment. Called on the thread running PerceptionSystem.
using LosRaycastFn = std::function<bool(const glm::vec3 &from, const glm::vec3 &to,
                                        ecs::Entity observer, ecs::Entity target)>;

/// Gameplay or NavigationSystem sets preferred_velocity; CrowdAvoidanceSystem writes
/// resolved_velocity and moves the transform. Speeds are units per second. Agents avoid each other
/// only if their group masks intersect.
struct CrowdAgentComponent {
  f32 radius = 0.45f;
  f32 max_speed = 4.0f;
  f32 neighbor_radius = 3.0f;
  f32 avoidance_weight = 1.0f;
  glm::vec3 preferred_velocity{0.0f};
  glm::vec3 resolved_velocity{0.0f};
  u32 group_mask = 0xFFFFFFFFu;
  bool active = true;
  /// Set by NavigationSystem on an off-mesh link: preferred_velocity is then used as it is.
  bool on_link = false;
};

} // namespace mosaic::ai

MOSAIC_REFLECT_BEGIN(::mosaic::ai::CrowdAgentComponent)
MOSAIC_REFLECT_FIELD(radius)
MOSAIC_REFLECT_FIELD(max_speed)
MOSAIC_REFLECT_FIELD(neighbor_radius)
MOSAIC_REFLECT_FIELD(avoidance_weight)
MOSAIC_REFLECT_FIELD(group_mask)
MOSAIC_REFLECT_FIELD(active)
MOSAIC_REFLECT_END()

namespace mosaic::ai {

/// Sensor facing its transform's -Z. It detects targets whose team_id bit is set in
/// target_team_mask. detected_target is kept for memory_duration seconds after contact is lost.
struct PerceptionComponent {
  f32 sight_range = 18.0f;
  f32 sight_half_angle_rad = 0.78539816f; // 45 deg
  f32 hearing_range = 8.0f;
  u32 team_id = 1u;
  u32 target_team_mask = 1u << 0u;
  ecs::Entity detected_target = ecs::InvalidEntity;
  glm::vec3 last_known_target_pos{0.0f};
  f32 time_since_seen = 1e6f;
  f32 memory_duration = 5.0f;
  bool has_line_of_sight = false;
};

} // namespace mosaic::ai

MOSAIC_REFLECT_BEGIN(::mosaic::ai::PerceptionComponent)
MOSAIC_REFLECT_FIELD(sight_range)
MOSAIC_REFLECT_FIELD(sight_half_angle_rad)
MOSAIC_REFLECT_FIELD(hearing_range)
MOSAIC_REFLECT_FIELD(team_id)
MOSAIC_REFLECT_FIELD(target_team_mask)
MOSAIC_REFLECT_FIELD(memory_duration)
MOSAIC_REFLECT_END()

namespace mosaic::ai {

/// Marks an entity as perceivable. It is heard within hearing_range + noise_radius, regardless of
/// facing or walls; team ids of 32 or more are never detected.
struct PerceptionTargetComponent {
  u32 team_id = 0u;
  f32 noise_radius = 0.0f;
  bool detectable = true;
};

} // namespace mosaic::ai

MOSAIC_REFLECT_BEGIN(::mosaic::ai::PerceptionTargetComponent)
MOSAIC_REFLECT_FIELD(team_id)
MOSAIC_REFLECT_FIELD(noise_radius)
MOSAIC_REFLECT_FIELD(detectable)
MOSAIC_REFLECT_END()

namespace mosaic::ai {

/// Moves active crowd agents by the avoidance solver, separates overlaps and keeps them on the
/// TiledNavMesh resource when there is one.
struct MOSAIC_AI_API CrowdAvoidanceSystem final : ecs::System {
  [[nodiscard]] ecs::SystemDescription Describe() const override;
  void Execute(ecs::SystemContext &ctx) override;
};

/// Updates each sensor, preferring seen over heard targets and then the nearest. Sight is occluded
/// by `los_raycast`, or else by a navmesh raycast when a navmesh exists.
struct MOSAIC_AI_API PerceptionSystem final : ecs::System {
  LosRaycastFn los_raycast;
  f32 eye_height_offset = 0.0f;

  [[nodiscard]] ecs::SystemDescription Describe() const override;
  void Execute(ecs::SystemContext &ctx) override;

private:
  world::OriginTracker origin_{};
};

} // namespace mosaic::ai
