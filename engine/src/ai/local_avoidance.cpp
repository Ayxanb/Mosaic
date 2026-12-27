#include <mosaic/ai/local_avoidance.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <span>
#include <vector>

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

[[nodiscard]] constexpr u32 HashCell(i32 cx, i32 cz, u32 mask) noexcept {
  const u32 ux = static_cast<u32>(cx) * 73856093u;
  const u32 uz = static_cast<u32>(cz) * 19349663u;
  return (ux ^ uz) & mask;
}

[[nodiscard]] std::size_t ChooseTableSize(std::size_t agent_count) noexcept {
  std::size_t size = 64u;
  const std::size_t target = agent_count * 2u;
  constexpr std::size_t kMaxBuckets = std::size_t{1u} << 22u;
  while (size < target && size < kMaxBuckets) {
    size <<= 1u;
  }
  return size;
}

} /* namespace */

void LocalAvoidanceSolver::ComputeVelocities(std::span<const AvoidanceAgent> agents,
                                             std::vector<glm::vec3> &out_velocities,
                                             const AvoidanceConfig &cfg) {
  const std::size_t count = agents.size();
  out_velocities.resize(count);
  if (count == 0u) {
    return;
  }

  const f32 neighbor_dist = SanitizeNonNeg(cfg.neighbor_dist, 0.0f);
  const f32 time_horizon = SanitizeNonNeg(cfg.time_horizon, 1.0f);
  const f32 separation_weight = SanitizeNonNeg(cfg.separation_weight, 1.0f);
  const f32 vertical_tolerance = SanitizeNonNeg(cfg.vertical_tolerance, 1.5f);

  f32 max_radius = 0.0f;
  f32 max_neighbor_dist = neighbor_dist;
  for (std::size_t i = 0u; i < count; ++i) {
    max_radius = std::max(max_radius, SanitizeNonNeg(agents[i].radius, 0.0f));
    if (std::isfinite(agents[i].neighbor_radius) && agents[i].neighbor_radius >= 0.0f) {
      max_neighbor_dist = std::max(max_neighbor_dist, agents[i].neighbor_radius);
    }
  }

  /* Cell size >= max(2 * R_max, max_neighbor_dist + R_max) guarantees that every
     neighbor within max(effective_neighbor_dist, a.radius + b.radius) lies
     inside the 3x3 cell neighborhood. */
  const f32 cell_size = std::max({2.0f * max_radius, max_neighbor_dist + max_radius, 1e-3f});
  const f32 inv_cell_size = 1.0f / cell_size;

  const std::size_t table_size = ChooseTableSize(count);
  const u32 bucket_mask = static_cast<u32>(table_size - 1u);

  const FrameScratch<u32> agent_buckets_mem(count);
  const FrameScratch<u32> cell_offsets_mem(table_size + 1u);
  const FrameScratch<u32> write_cursor_mem(table_size);
  const FrameScratch<u32> sorted_indices_mem(count);
  const std::span<u32> agent_buckets = agent_buckets_mem.Span();
  const std::span<u32> cell_offsets = cell_offsets_mem.Span();
  const std::span<u32> write_cursor = write_cursor_mem.Span();
  const std::span<u32> sorted_indices = sorted_indices_mem.Span();
  std::ranges::fill(write_cursor, 0u); /* per-bucket counts until pass 2 */

  /* Pass 1: hash each agent into a bucket and tally per-bucket counts. */
  for (std::size_t i = 0u; i < count; ++i) {
    const glm::vec3 pos = SanitizeVec3(agents[i].position);
    const i32 cx = QuantizeCell(pos.x, inv_cell_size);
    const i32 cz = QuantizeCell(pos.z, inv_cell_size);
    const u32 bucket = HashCell(cx, cz, bucket_mask);
    agent_buckets[i] = bucket;
    ++write_cursor[bucket];
  }

  /* Pass 2: exclusive prefix sum to compute contiguous bucket ranges. */
  u32 running = 0u;
  for (std::size_t b = 0u; b < table_size; ++b) {
    cell_offsets[b] = running;
    running += write_cursor[b];
    write_cursor[b] = cell_offsets[b];
  }
  cell_offsets[table_size] = running;

  /* Pass 3: counting-sort scatter into flat sorted_indices (zero per-cell
     heap allocations, preserving ascending agent order within each bucket). */
  for (std::size_t i = 0u; i < count; ++i) {
    const u32 bucket = agent_buckets[i];
    sorted_indices[write_cursor[bucket]++] = static_cast<u32>(i);
  }

  const f32 inv_horizon = time_horizon > 1e-4f ? (1.0f / time_horizon) : 1.0f;

  for (std::size_t i = 0u; i < count; ++i) {
    const AvoidanceAgent &a = agents[i];
    const glm::vec3 pos_a = SanitizeVec3(a.position);
    const glm::vec3 vel_a = SanitizeVec3(a.velocity);
    const glm::vec3 pref_a = SanitizeVec3(a.preferred_velocity);
    const f32 radius_a = SanitizeNonNeg(a.radius, 0.0f);
    const f32 max_speed_a = SanitizeNonNeg(a.max_speed, 0.0f);
    const f32 weight_a = SanitizeNonNeg(a.avoidance_weight, 1.0f);
    const f32 agent_neighbor_dist = (std::isfinite(a.neighbor_radius) && a.neighbor_radius >= 0.0f)
                                        ? a.neighbor_radius
                                        : neighbor_dist;

    const glm::vec2 pref(pref_a.x, pref_a.z);
    glm::vec2 steer = pref;

    if (weight_a > 0.0f) {
      const i32 cx = QuantizeCell(pos_a.x, inv_cell_size);
      const i32 cz = QuantizeCell(pos_a.z, inv_cell_size);

      /* Track probed buckets across the 3x3 neighborhood so hash collisions
         between two neighbor cells never double-count the same agent. */
      std::array<u32, 9> probed_buckets{};
      u32 probed_count = 0u;

      for (i32 dz = -1; dz <= 1; ++dz) {
        for (i32 dx = -1; dx <= 1; ++dx) {
          const u32 bucket = HashCell(cx + dx, cz + dz, bucket_mask);
          bool already_probed = false;
          for (u32 p = 0u; p < probed_count; ++p) {
            if (probed_buckets[p] == bucket) {
              already_probed = true;
              break;
            }
          }
          if (already_probed) {
            continue;
          }
          probed_buckets[probed_count++] = bucket;

          const u32 begin = cell_offsets[bucket];
          const u32 end = cell_offsets[bucket + 1u];
          for (u32 k = begin; k < end; ++k) {
            const std::size_t j = static_cast<std::size_t>(sorted_indices[k]);
            if (i == j)
              continue;
            const AvoidanceAgent &b = agents[j];
            if ((a.group_mask & b.group_mask) == 0u)
              continue;
            const glm::vec3 pos_b = SanitizeVec3(b.position);
            if (std::abs(pos_a.y - pos_b.y) > vertical_tolerance)
              continue;

            const f32 radius_b = SanitizeNonNeg(b.radius, 0.0f);
            const f32 combined_r = radius_a + radius_b;
            const f32 query_r = std::max(agent_neighbor_dist, combined_r);
            const glm::vec2 rel_pos(pos_b.x - pos_a.x, pos_b.z - pos_a.z);
            const f32 dist_sq = glm::dot(rel_pos, rel_pos);
            if (!std::isfinite(dist_sq) || dist_sq > query_r * query_r)
              continue;

            const f32 dist = std::sqrt(dist_sq);

            /* Immediate overlap separation */
            if (dist < combined_r) {
              glm::vec2 push_dir(1.0f, 0.0f);
              if (dist > 1e-5f) {
                push_dir = -rel_pos / dist;
              } else {
                const f32 angle = static_cast<f32>(i) * 2.3999632f;
                push_dir = glm::vec2(std::cos(angle), std::sin(angle));
              }
              const f32 overlap = (combined_r - dist) * inv_horizon;
              steer += push_dir * (overlap * separation_weight * weight_a);
              continue;
            }

            if (!std::isfinite(dist) || dist <= 1e-5f)
              continue;

            /* Predictive reciprocal velocity-obstacle repulsion */
            const glm::vec3 vel_b = SanitizeVec3(b.velocity);
            const glm::vec2 rel_vel(vel_a.x - vel_b.x, vel_a.z - vel_b.z);
            const f32 closing = glm::dot(rel_vel, rel_pos) / dist;
            if (!std::isfinite(closing) || closing <= 1e-6f)
              continue;

            const f32 ttc = (dist - combined_r) / closing;
            if (std::isfinite(ttc) && ttc < time_horizon) {
              const glm::vec2 away = -rel_pos / dist;
              const glm::vec2 tangent(-away.y, away.x);
              const f32 urgency = (time_horizon - std::max(ttc, 0.0f)) * inv_horizon;
              const f32 side =
                  (rel_vel.x * rel_pos.y - rel_vel.y * rel_pos.x) >= 0.0f ? 1.0f : -1.0f;
              steer += (away * 0.7f + tangent * (0.3f * side)) *
                       (urgency * separation_weight * weight_a * max_speed_a * 0.5f);
            }
          }
        }
      }
    }

    const f32 speed = glm::length(steer);
    if (!std::isfinite(speed)) {
      steer = glm::vec2(0.0f);
    } else if (speed > max_speed_a && speed > 1e-5f) {
      steer = (steer / speed) * max_speed_a;
    }

    glm::vec3 out_vel(steer.x, pref_a.y, steer.y);
    if (!IsFiniteVec3(out_vel))
      out_vel = glm::vec3(0.0f);
    out_velocities[i] = out_vel;
  }
}

} /* namespace mosaic::ai */
