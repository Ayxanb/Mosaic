#include <mosaic/ai/crowd_agent.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <span>
#include <utility>
#include <vector>

#include <mosaic/ai/local_avoidance.hpp>
#include <mosaic/ai/tiled_navmesh.hpp>
#include <mosaic/core/frame_allocator.hpp>

namespace mosaic::ai {

namespace {

[[nodiscard]] bool IsFiniteVec3(const glm::vec3 &v) noexcept {
  return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

[[nodiscard]] glm::vec3 SanitizeVec3(const glm::vec3 &v) noexcept {
  return glm::vec3(std::isfinite(v.x) ? v.x : 0.0f, std::isfinite(v.y) ? v.y : 0.0f,
                   std::isfinite(v.z) ? v.z : 0.0f);
}

[[nodiscard]] f32 SanitizeNonNeg(f32 v, f32 fallback) noexcept {
  if (!std::isfinite(v))
    return fallback;
  return v > 0.0f ? v : 0.0f;
}

[[nodiscard]] i32 QuantizeCell(f32 coord, f32 inv_cell_size) noexcept {
  const f64 scaled = static_cast<f64>(coord) * static_cast<f64>(inv_cell_size);
  if (!std::isfinite(scaled))
    return 0;
  constexpr f64 kMaxCell = 1.0e9;
  const f64 clamped = std::clamp(std::floor(scaled), -kMaxCell, kMaxCell);
  return static_cast<i32>(clamped);
}

[[nodiscard]] u64 PackCellKey(i32 cx, i32 cz) noexcept {
  return (static_cast<u64>(static_cast<u32>(cx)) << 32u) | static_cast<u64>(static_cast<u32>(cz));
}

struct ActiveCrowdEntry {
  CrowdAgentComponent *agent = nullptr;
  ecs::TransformComponent *tr = nullptr;
  glm::vec3 prev_pos{0.0f};
  glm::vec3 pos{0.0f};
  glm::vec3 pref_vel{0.0f};
  f32 radius = 0.45f;
  f32 max_speed = 4.0f;
  f32 neighbor_radius = 3.0f;
  f32 avoidance_weight = 1.0f;
  u32 group_mask = 0xFFFFFFFFu;
};

struct CellEntry {
  u64 key;
  u32 index;
};

struct TargetEntry {
  ecs::Entity entity = ecs::InvalidEntity;
  glm::vec3 pos{0.0f};
  u32 team_id = 0u;
  f32 noise_radius = 0.0f;
};

[[nodiscard]] glm::vec3 ClampToNavMesh(const TiledNavMesh *mesh, const glm::vec3 &prev_pos,
                                       const glm::vec3 &candidate_pos) {
  if (mesh == nullptr)
    return candidate_pos;
  glm::vec3 clamped = candidate_pos;
  if (mesh->MoveAlongSurface(prev_pos, candidate_pos, clamped)) {
    return IsFiniteVec3(clamped) ? clamped : prev_pos;
  }
  if (mesh->FindNearestPoint(candidate_pos, glm::vec3(2.0f, 4.0f, 2.0f), clamped)) {
    return IsFiniteVec3(clamped) ? clamped : prev_pos;
  }
  return prev_pos;
}

} /* namespace */

ecs::SystemDescription CrowdAvoidanceSystem::Describe() const {
  ecs::SystemDescription desc;
  desc.name = "mosaic.ai.crowd_avoidance";
  desc.phase = ecs::SystemPhase::Update;
  desc.writes = ecs::ComponentIds<CrowdAgentComponent, ecs::TransformComponent>();
  desc.read_resources = ecs::ResourceIds<TiledNavMesh>();
  desc.after = {"mosaic.ai.navigation"};
  return desc;
}

void CrowdAvoidanceSystem::Execute(ecs::SystemContext &ctx) {
  auto &world = *ctx.world;
  const f32 dt = SanitizeNonNeg(ctx.dt, 0.0f);

  const TiledNavMesh *mesh = ctx.resources.TryGet<const TiledNavMesh>();
  if (mesh && !mesh->IsValid())
    mesh = nullptr;

  std::vector<ActiveCrowdEntry> entries;
  std::vector<AvoidanceAgent> solver_agents;
  f32 max_neighbor_radius = 1.0f;
  f32 max_agent_radius = 0.0f;

  for (auto [e, agent, tr] : world.View<CrowdAgentComponent, ecs::TransformComponent>()) {
    (void)e;
    if (!agent.active)
      continue;

    ActiveCrowdEntry item;
    item.agent = &agent;
    item.tr = &tr;
    item.prev_pos = SanitizeVec3(tr.position);
    item.pos = item.prev_pos;
    item.pref_vel = SanitizeVec3(agent.preferred_velocity);
    item.radius = std::max(0.05f, SanitizeNonNeg(agent.radius, 0.45f));
    item.max_speed = SanitizeNonNeg(agent.max_speed, 4.0f);
    item.neighbor_radius = SanitizeNonNeg(agent.neighbor_radius, 3.0f);
    item.avoidance_weight = SanitizeNonNeg(agent.avoidance_weight, 1.0f);
    item.group_mask = agent.group_mask;

    glm::vec3 cur_vel = SanitizeVec3(agent.resolved_velocity);
    const glm::vec2 cur_2d(cur_vel.x, cur_vel.z);
    if (glm::dot(cur_2d, cur_2d) <= 1e-6f) {
      cur_vel = item.pref_vel;
    }

    AvoidanceAgent sa;
    sa.position = item.pos;
    sa.velocity = cur_vel;
    sa.preferred_velocity = item.pref_vel;
    sa.radius = item.radius;
    sa.max_speed = item.max_speed;
    sa.neighbor_radius = item.neighbor_radius + item.radius;
    sa.avoidance_weight = item.avoidance_weight;
    sa.group_mask = item.group_mask;

    if (item.neighbor_radius > max_neighbor_radius)
      max_neighbor_radius = item.neighbor_radius;
    if (item.radius > max_agent_radius)
      max_agent_radius = item.radius;

    entries.push_back(item);
    solver_agents.push_back(sa);
  }

  const std::size_t count = entries.size();
  if (count == 0u)
    return;

  AvoidanceConfig solver_cfg;
  solver_cfg.neighbor_dist = max_neighbor_radius + max_agent_radius;
  solver_cfg.time_horizon = 1.5f;
  solver_cfg.separation_weight = 2.5f;
  solver_cfg.vertical_tolerance = std::max(1.5f, 2.0f * max_agent_radius);

  std::vector<glm::vec3> resolved;
  LocalAvoidanceSolver::ComputeVelocities(solver_agents, resolved, solver_cfg);
  for (std::size_t i = 0u; i < count; ++i) {
    if (entries[i].agent->on_link) {
      resolved[i] = entries[i].pref_vel;
    }
  }

  /* Write back velocities and integrate positions (clamped to navmesh if present). */
  for (std::size_t i = 0u; i < count; ++i) {
    ActiveCrowdEntry &a = entries[i];
    a.agent->resolved_velocity = resolved[i];

    const bool has_motion =
        (glm::dot(a.pref_vel, a.pref_vel) > 0.0f) || (glm::dot(resolved[i], resolved[i]) > 0.0f);
    if (dt > 0.0f && has_motion) {
      glm::vec3 next_pos = a.pos + resolved[i] * dt;
      if (IsFiniteVec3(next_pos)) {
        if (!a.agent->on_link) {
          next_pos = ClampToNavMesh(mesh, a.prev_pos, next_pos);
        }
        a.pos = next_pos;
        a.tr->position = next_pos;
        a.tr->dirty = true;
      }
    }
  }

  /* Post-integration Jacobi overlap projection to preserve minimum separation
     under high crowd density, re-clamped onto the navmesh so crowds never push
     agents off ledges or through walls. */
  if (dt > 0.0f && count > 1u) {
    constexpr f32 kSeparationBufferRatio = 1.25f;
    const f32 max_query_radius = std::max(max_neighbor_radius + max_agent_radius,
                                          2.0f * max_agent_radius * kSeparationBufferRatio);
    const bool use_grid =
        (count > 32u) && std::isfinite(max_query_radius) && (max_query_radius <= 64.0f);
    const f32 cell_size = std::max(1.0f, std::isfinite(max_query_radius) ? max_query_radius : 1.0f);
    const f32 inv_cell_size = 1.0f / cell_size;

    const FrameScratch<glm::vec2> pos_corr_mem(count);
    const FrameScratch<CellEntry> grid_mem(use_grid ? count : 0u);
    const std::span<glm::vec2> pos_corr = pos_corr_mem.Span();
    const std::span<CellEntry> grid = grid_mem.Span();
    std::ranges::fill(pos_corr, glm::vec2(0.0f));
    if (use_grid) {
      for (std::size_t i = 0u; i < count; ++i) {
        const i32 cx = QuantizeCell(entries[i].pos.x, inv_cell_size);
        const i32 cz = QuantizeCell(entries[i].pos.z, inv_cell_size);
        grid[i] = CellEntry{PackCellKey(cx, cz), static_cast<u32>(i)};
      }
      std::sort(grid.begin(), grid.end(), [](const CellEntry &a, const CellEntry &b) {
        return a.key < b.key || (a.key == b.key && a.index < b.index);
      });
    }

    for (std::size_t i = 0u; i < count; ++i) {
      const ActiveCrowdEntry &a = entries[i];
      if (a.avoidance_weight <= 0.0f || a.agent->on_link)
        continue;

      auto accumulate_overlap = [&](std::size_t j) {
        if (i == j)
          return;
        const ActiveCrowdEntry &b = entries[j];
        if ((a.group_mask & b.group_mask) == 0u)
          return;
        const f32 vertical_tol = std::max(1.5f, a.radius + b.radius);
        if (std::abs(a.pos.y - b.pos.y) > vertical_tol)
          return;

        const glm::vec2 rel(b.pos.x - a.pos.x, b.pos.z - a.pos.z);
        const f32 combined_r = a.radius + b.radius;
        const f32 dist_sq = glm::dot(rel, rel);
        if (!std::isfinite(dist_sq) || dist_sq >= combined_r * combined_r)
          return;

        const f32 dist = std::sqrt(dist_sq);
        glm::vec2 away(1.0f, 0.0f);
        if (dist > 1e-5f) {
          away = -rel / dist;
        } else {
          const f32 angle = static_cast<f32>(i) * 2.3999632f;
          away = glm::vec2(std::cos(angle), std::sin(angle));
        }
        const f32 penetration = combined_r - dist;
        pos_corr[i] += away * (0.5f * penetration);
      };

      if (use_grid) {
        const i32 cx = QuantizeCell(a.pos.x, inv_cell_size);
        const i32 cz = QuantizeCell(a.pos.z, inv_cell_size);
        for (i32 dz = -1; dz <= 1; ++dz) {
          for (i32 dx = -1; dx <= 1; ++dx) {
            const u64 cell_key = PackCellKey(cx + dx, cz + dz);
            auto it = std::lower_bound(grid.begin(), grid.end(), cell_key,
                                       [](const CellEntry &ce, u64 k) { return ce.key < k; });
            while (it != grid.end() && it->key == cell_key) {
              accumulate_overlap(it->index);
              ++it;
            }
          }
        }
      } else {
        for (std::size_t j = 0u; j < count; ++j)
          accumulate_overlap(j);
      }
    }

    for (std::size_t i = 0u; i < count; ++i) {
      glm::vec2 corr = pos_corr[i];
      const f32 corr_len = glm::length(corr);
      if (!std::isfinite(corr_len) || corr_len <= 1e-6f)
        continue;
      const f32 max_corr = std::max(entries[i].radius * 0.5f, entries[i].max_speed * dt);
      if (corr_len > max_corr)
        corr = (corr / corr_len) * max_corr;

      glm::vec3 next_pos = entries[i].pos + glm::vec3(corr.x, 0.0f, corr.y);
      if (IsFiniteVec3(next_pos)) {
        next_pos = ClampToNavMesh(mesh, entries[i].pos, next_pos);
        entries[i].pos = next_pos;
        entries[i].tr->position = next_pos;
        entries[i].tr->dirty = true;
      }
    }
  }
}

ecs::SystemDescription PerceptionSystem::Describe() const {
  ecs::SystemDescription desc;
  desc.name = "mosaic.ai.perception";
  desc.phase = ecs::SystemPhase::Update;
  desc.reads = ecs::ComponentIds<ecs::TransformComponent, PerceptionTargetComponent>();
  desc.writes = ecs::ComponentIds<PerceptionComponent>();
  desc.read_resources = ecs::ResourceIds<TiledNavMesh>();
  return desc;
}

void PerceptionSystem::Execute(ecs::SystemContext &ctx) {
  auto &world = *ctx.world;
  const f32 dt = SanitizeNonNeg(ctx.dt, 0.0f);

  if (const glm::vec3 moved = origin_.Moved(world); moved != glm::vec3(0.0f)) {
    for (auto [entity, sensor] : world.View<PerceptionComponent>())
      sensor.last_known_target_pos -= moved;
  }

  const TiledNavMesh *navmesh = ctx.resources.TryGet<const TiledNavMesh>();
  if (navmesh && !navmesh->IsValid())
    navmesh = nullptr;

  std::vector<TargetEntry> targets;
  for (auto [e, target, tr] : world.View<PerceptionTargetComponent, ecs::TransformComponent>()) {
    if (!target.detectable || !IsFiniteVec3(tr.position))
      continue;
    TargetEntry entry;
    entry.entity = e;
    entry.pos = tr.position;
    entry.team_id = target.team_id;
    entry.noise_radius = SanitizeNonNeg(target.noise_radius, 0.0f);
    targets.push_back(entry);
  }

  const glm::vec3 eye_offset(0.0f, std::isfinite(eye_height_offset) ? eye_height_offset : 0.0f,
                             0.0f);

  for (auto [sensor_entity, sensor, tr] :
       world.View<PerceptionComponent, ecs::TransformComponent>()) {
    if (!IsFiniteVec3(tr.position))
      continue;

    glm::vec3 fwd = tr.rotation * glm::vec3(0.0f, 0.0f, -1.0f);
    const f32 fwd_len = glm::length(fwd);
    if (!std::isfinite(fwd_len) || fwd_len <= 1e-6f) {
      fwd = glm::vec3(0.0f, 0.0f, -1.0f);
    } else {
      fwd /= fwd_len;
    }

    const f32 sight_range = SanitizeNonNeg(sensor.sight_range, 0.0f);
    const f32 sight_range_sq = sight_range * sight_range;
    const f32 clamped_half_angle =
        std::clamp(SanitizeNonNeg(sensor.sight_half_angle_rad, 0.78539816f), 0.0f, 3.14159265f);
    const f32 cos_half_angle = std::cos(clamped_half_angle);
    const f32 hearing_range = SanitizeNonNeg(sensor.hearing_range, 0.0f);

    ecs::Entity best_entity = ecs::InvalidEntity;
    glm::vec3 best_pos{0.0f};
    f32 best_dist_sq = F32_MAX;
    bool best_seen = false;

    for (const TargetEntry &t : targets) {
      if (t.entity == sensor_entity)
        continue;
      if (t.team_id >= 32u)
        continue;
      if ((sensor.target_team_mask & (1u << t.team_id)) == 0u)
        continue;

      const glm::vec3 to_target = t.pos - tr.position;
      const f32 dist_sq = glm::dot(to_target, to_target);
      if (!std::isfinite(dist_sq))
        continue;

      bool seen = false;
      if (sight_range > 0.0f && dist_sq <= sight_range_sq) {
        if (dist_sq <= 1e-8f) {
          seen = true;
        } else {
          const glm::vec3 dir = to_target / std::sqrt(dist_sq);
          seen = glm::dot(fwd, dir) >= cos_half_angle;
        }
      }

      /* Occlusion test: prefer injectable physics/world raycast hook, falling
         back to TiledNavMesh::Raycast when a navmesh is attached. */
      if (seen && dist_sq > 1e-8f) {
        const glm::vec3 ray_from = tr.position + eye_offset;
        const glm::vec3 ray_to = t.pos + eye_offset;
        if (los_raycast) {
          if (los_raycast(ray_from, ray_to, sensor_entity, t.entity))
            seen = false;
        } else if (navmesh != nullptr) {
          if (navmesh->Raycast(ray_from, ray_to))
            seen = false;
        }
      }

      bool heard = false;
      if (t.noise_radius > 0.0f && hearing_range > 0.0f) {
        const f32 effective_hear = hearing_range + t.noise_radius;
        heard = dist_sq <= (effective_hear * effective_hear);
      }

      if (!seen && !heard)
        continue;

      const bool better = (best_entity == ecs::InvalidEntity) || (seen && !best_seen) ||
                          (seen == best_seen && dist_sq < best_dist_sq);
      if (better) {
        best_entity = t.entity;
        best_pos = t.pos;
        best_dist_sq = dist_sq;
        best_seen = seen;
      }
    }

    if (best_entity != ecs::InvalidEntity) {
      sensor.detected_target = best_entity;
      sensor.last_known_target_pos = best_pos;
      sensor.time_since_seen = 0.0f;
      sensor.has_line_of_sight = best_seen;
    } else {
      sensor.has_line_of_sight = false;
      const f32 next_time = SanitizeNonNeg(sensor.time_since_seen, 1e6f) + dt;
      sensor.time_since_seen = std::min(next_time, 1e6f);

      if (sensor.detected_target != ecs::InvalidEntity) {
        const f32 mem_dur = SanitizeNonNeg(sensor.memory_duration, 0.0f);
        if (sensor.time_since_seen > mem_dur || !world.IsValid(sensor.detected_target)) {
          sensor.detected_target = ecs::InvalidEntity;
        }
      }
    }
  }
}

} /* namespace mosaic::ai */
