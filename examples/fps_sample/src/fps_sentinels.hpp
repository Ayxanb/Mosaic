#pragma once

/* Sentinel drones: a behavior tree picks a goal, the navmesh agent paths to it,
   and crowd avoidance moves the drone. Free of any graphics dependency. */

#include <array>
#include <memory>

#include <glm/vec3.hpp>

#include <mosaic/ai/behavior_tree.hpp>
#include <mosaic/ai/tiled_navmesh.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/ecs/ecs_runtime.hpp>
#include <mosaic/ecs/world.hpp>

namespace fps_sample {

constexpr f32 kSentinelHeight = 1.15f; /* hover above the navmesh */

struct SentinelBotComponent {
  std::array<glm::vec3, 3> waypoints{};
  u32 current_waypoint = 0u;
  glm::vec3 spawn_pos{0.0f};
  f32 scatter_timer = 0.0f;
  glm::vec3 scatter_dir{0.0f};
  f32 hover_phase = 0.0f;
  f32 ground_y = 0.0f; /* navmesh height under the drone */
  bool alerted = false;
};

struct SentinelTuning {
  f32 patrol_speed = 2.6f;
  f32 chase_speed = 4.6f;
  f32 standoff = 3.2f;
};

/* Flee while scattered, else engage a perceived target, else patrol. Ticked on
   entities with SentinelBotComponent, TransformComponent, PerceptionComponent
   and NavMeshAgentComponent. */
[[nodiscard]] std::shared_ptr<mosaic::ai::BehaviorTree>
MakeSentinelBehaviorTree(const SentinelTuning &tuning);

/* Bakes the walkable surface from the static, solid box colliders of `world`.
   World transforms must be current. */
[[nodiscard]] mosaic::Result<mosaic::ai::TiledNavMesh>
BuildArenaNavMesh(const mosaic::ecs::World &world);

/* Requires the AI module, whose systems these are ordered against. */
[[nodiscard]] mosaic::VoidResult RegisterSentinelSystems(mosaic::ecs::EcsRuntime &runtime);

} /* namespace fps_sample */
