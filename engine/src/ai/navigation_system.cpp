#include <mosaic/ai/navigation.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>

#include <mosaic/ai/crowd_agent.hpp>
#include <mosaic/ai/tiled_navmesh.hpp>
#include <mosaic/ecs/components_core.hpp>

namespace mosaic::ai {

namespace {

[[nodiscard]] bool TryConsumeRepathBudget(std::atomic<u32> &remaining, bool budgeted) noexcept {
  if (!budgeted)
    return true;
  u32 cur = remaining.load(std::memory_order_relaxed);
  while (cur > 0u) {
    if (remaining.compare_exchange_weak(cur, cur - 1u, std::memory_order_acq_rel,
                                        std::memory_order_relaxed)) {
      return true;
    }
  }
  return false;
}

[[nodiscard]] glm::vec3 ComputeDesiredVelocity(const glm::vec3 &pos,
                                               const std::vector<glm::vec3> &waypoints, u32 &next,
                                               f32 speed, f32 arrive_radius, f32 dt) noexcept {
  while (next < waypoints.size()) {
    const glm::vec3 to = waypoints[next] - pos;
    const f32 dist = glm::length(to);
    if (!std::isfinite(dist) || dist <= arrive_radius) {
      ++next;
      continue;
    }
    const f32 clamped_speed = (std::isfinite(speed) && speed > 0.0f) ? speed : 0.0f;
    if (clamped_speed <= 0.0f)
      return glm::vec3(0.0f);
    const f32 eff_speed = (dt > 1e-4f) ? std::min(clamped_speed, dist / dt) : clamped_speed;
    return (to / dist) * eff_speed;
  }
  return glm::vec3(0.0f);
}

[[nodiscard]] bool OnLink(const NavMeshAgentComponent &agent) {
  return agent.next > 0u && agent.next < agent.path.size() &&
         std::ranges::find(agent.links, agent.next - 1u) != agent.links.end();
}

void FindAgentPath(const TiledNavMesh &mesh, const glm::vec3 &from, NavMeshAgentComponent &agent) {
  std::vector<NavPathPoint> points;
  (void)mesh.FindDetailedPath(from, agent.target, points); /* no points when there is no path */
  agent.path.clear();
  agent.links.clear();
  agent.next = 0u;
  for (const NavPathPoint &point : points) {
    if (point.is_off_mesh) {
      agent.links.push_back(static_cast<u32>(agent.path.size()));
    }
    agent.path.push_back(point.position);
  }
}

} /* namespace */

ecs::SystemDescription NavigationSystem::Describe() const {
  return ecs::SystemDescription{
      .name = "mosaic.ai.navigation",
      .phase = ecs::SystemPhase::Update,
      .writes =
          ecs::ComponentIds<NavMeshAgentComponent, CrowdAgentComponent, ecs::TransformComponent>(),
      .write_resources = ecs::ResourceIds<TiledNavMesh>(),
      .after = {"mosaic.ai.behavior_tree"},
  };
}

void NavigationSystem::Execute(ecs::SystemContext &ctx) {
  auto &world = *ctx.world;
  const f32 dt = (std::isfinite(ctx.dt) && ctx.dt > 0.0f) ? ctx.dt : 0.0f;

  if (const glm::vec3 moved = origin_.Moved(world); moved != glm::vec3(0.0f)) {
    for (auto [entity, agent] : world.View<NavMeshAgentComponent>()) {
      agent.target -= moved;
      for (glm::vec3 &waypoint : agent.path)
        waypoint -= moved;
    }
  }

  /* Automatically pump asynchronous dirty-tile rebuilds before repathing so
     games never stall on manual polling. */
  TiledNavMesh *mutable_mesh = ctx.resources.TryGet<TiledNavMesh>();
  if (mutable_mesh)
    mutable_mesh->SetOrigin(world.Origin());
  if (mutable_mesh && mutable_mesh->IsValid() && auto_pump_navmesh) {
    (void)mutable_mesh->Pump(max_tile_dispatches_per_frame, max_tile_commits_per_frame);
  }

  const TiledNavMesh *mesh = mutable_mesh;
  if (mesh == nullptr)
    mesh = ctx.resources.TryGet<const TiledNavMesh>();
  if (mesh && !mesh->IsValid())
    mesh = nullptr;

  const u64 mesh_ver = mesh ? mesh->Version() : 0u;
  const bool budgeted = max_repaths_per_frame > 0u;
  std::atomic<u32> repaths_remaining{max_repaths_per_frame};

  world.View<NavMeshAgentComponent, ecs::TransformComponent>().ForEachParallel(
      [&world, mesh, mesh_ver, dt, budgeted, &repaths_remaining](
          ecs::Entity e, NavMeshAgentComponent &agent, ecs::TransformComponent &tr) {
        if (mesh && agent.has_target && !OnLink(agent)) {
          bool wants_repath = agent.needs_repath;
          if (!wants_repath && agent.last_mesh_version != mesh_ver) {
            if (agent.path.empty() ||
                mesh->IsPathAffectedByEdits(agent.path, agent.next, agent.last_mesh_version)) {
              wants_repath = true;
            } else {
              /* Active corridor did not cross any modified tile: advance
               * version without repathing. */
              agent.last_mesh_version = mesh_ver;
            }
          }

          if (wants_repath && TryConsumeRepathBudget(repaths_remaining, budgeted)) {
            FindAgentPath(*mesh, tr.position, agent);
            agent.last_mesh_version = mesh_ver;
            agent.needs_repath = false;
          }
        }

        if (world.Has<CrowdAgentComponent>(e)) {
          CrowdAgentComponent &crowd = world.Get<CrowdAgentComponent>(e);
          if (crowd.active) {
            agent.desired_velocity = ComputeDesiredVelocity(tr.position, agent.path, agent.next,
                                                            agent.speed, agent.arrive_radius, dt);
            crowd.preferred_velocity = agent.desired_velocity;
            crowd.on_link = OnLink(agent);
            if (agent.speed > 0.0f && std::isfinite(agent.speed))
              crowd.max_speed = agent.speed;
            return;
          }
        }

        const glm::vec3 prev_pos = tr.position;
        agent.desired_velocity = ComputeDesiredVelocity(tr.position, agent.path, agent.next,
                                                        agent.speed, agent.arrive_radius, dt);
        const bool on_link = OnLink(agent);
        if (StepAlongPath(tr, agent.path, agent.next, agent.speed, agent.arrive_radius, dt) &&
            mesh != nullptr && !on_link) {
          glm::vec3 clamped = tr.position;
          if (mesh->MoveAlongSurface(prev_pos, tr.position, clamped)) {
            tr.position = clamped;
            tr.dirty = true;
          }
        }
      });
}

} /* namespace mosaic::ai */
