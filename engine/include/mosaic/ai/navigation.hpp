#pragma once

// Shared navmesh bake parameters, kinematic path following, and the navmesh
// agent system.

#include <vector>

#include <glm/geometric.hpp>
#include <glm/glm.hpp>
#include <glm/vec3.hpp>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/reflect.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/system_scheduler.hpp>
#include <mosaic/ecs/world_origin.hpp>

namespace mosaic::ai {

/// Moves the transform toward waypoints[next] at `speed` units per second, advancing `next` within
/// `arrive_radius`. Returns false once the path is exhausted.
MOSAIC_INLINE bool StepAlongPath(ecs::TransformComponent &tr,
                                 const std::vector<glm::vec3> &waypoints, u32 &next, f32 speed,
                                 f32 arrive_radius, f32 dt) {
  if (next >= waypoints.size())
    return false;

  const glm::vec3 target = waypoints[next];
  const glm::vec3 to = target - tr.position;
  const f32 dist = glm::length(to);

  if (dist <= arrive_radius) {
    ++next;
    return next < waypoints.size();
  }

  const f32 step = speed * dt;
  if (step >= dist) {
    tr.position = target;
    ++next;
  } else {
    tr.position += (to / dist) * step;
  }
  return true;
}

/// Recast bake parameters for every tile. Linear sizes are world units.
struct NavMeshBuildConfig {
  f32 cell_size = 0.3f;
  f32 cell_height = 0.2f;
  f32 walkable_slope_deg = 45.0f;
  f32 walkable_height = 2.0f;
  f32 walkable_climb = 0.9f;
  f32 walkable_radius = 0.6f;
  f32 max_edge_len = 12.0f;
  f32 max_simplification_err = 1.3f;
  f32 min_region_size = 8.0f; // cells; squared into an area
  f32 merge_region_size = 20.0f;
  f32 detail_sample_dist = 6.0f;
  f32 detail_sample_max_error = 1.0f;
};

// Navmesh path-following:
// A project publishes a baked TiledNavMesh as an App service
// (app.EmplaceResource<TiledNavMesh>(...)) or an ECS resource
// (resources.Add<TiledNavMesh>(...)) and calls agent.SetTarget(pos);
// NavigationSystem automatically pumps dirty tile builds, repaths on demand
// (with localized tile-version invalidation and optional per-frame budgeting),
// and computes desired steering velocity. When an entity also owns an active
// CrowdAgentComponent, NavigationSystem feeds `CrowdAgentComponent::preferred_velocity`
// and defers TransformComponent integration + navmesh clamping to
// CrowdAvoidanceSystem. Standalone agents step and clamp directly onto the
// navmesh surface. An off-mesh link is crossed in a straight line from its start to its end,
// off the surface and without avoidance; a new target waits until the agent has landed.

/// Path follower driven by NavigationSystem; call SetTarget to (re)path. With an active
/// CrowdAgentComponent it only sets preferred_velocity and leaves movement to CrowdAvoidanceSystem.
/// A failed search clears the path until the navmesh version or the target changes.
struct NavMeshAgentComponent {
  glm::vec3 target{0.0f};
  bool has_target = false;
  bool needs_repath = false;
  u64 last_mesh_version = 0u;
  std::vector<glm::vec3> path;
  /// Indices into path of the waypoints where an off-mesh link starts; the next one is its end.
  std::vector<u32> links;
  u32 next = 0;
  f32 speed = 3.5f;
  f32 arrive_radius = 0.3f;
  glm::vec3 desired_velocity{0.0f};

  void SetTarget(glm::vec3 t) {
    target = t;
    has_target = true;
    needs_repath = true;
  }
  /// True when no waypoint remains, including before a path has been found.
  [[nodiscard]] bool Done() const { return next >= path.size(); }
};

} // namespace mosaic::ai

// Tuning only: a path belongs to the live navmesh, so set the target again after loading.
MOSAIC_REFLECT_BEGIN(::mosaic::ai::NavMeshAgentComponent)
MOSAIC_REFLECT_FIELD(speed)
MOSAIC_REFLECT_FIELD(arrive_radius)
MOSAIC_REFLECT_END()

namespace mosaic::ai {

/// Pumps the TiledNavMesh resource, repaths agents whose corridor changed and steers them. When the
/// origin of the world moves, the mesh and the paths of the agents follow.
/// max_repaths_per_frame 0 means unlimited; the AI module sets 32.
struct MOSAIC_AI_API NavigationSystem final : ecs::System {
  u32 max_repaths_per_frame = 0u;
  u32 max_tile_dispatches_per_frame = 4u;
  u32 max_tile_commits_per_frame = 4u;
  bool auto_pump_navmesh = true;

  [[nodiscard]] ecs::SystemDescription Describe() const override;
  void Execute(ecs::SystemContext &ctx) override;

private:
  world::OriginTracker origin_{};
};

} // namespace mosaic::ai
