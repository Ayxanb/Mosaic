#pragma once

// Deterministic reciprocal local avoidance solver for crowd/colony agents.
// Computes collision-free horizontal steering velocities from each agent's
// preferred velocity, radius, and nearby neighbors without external deps.

#include <mosaic/base/defines.hpp>
#include <mosaic/base/export.hpp>

#include <glm/glm.hpp>

#include <span>
#include <vector>

namespace mosaic::ai {

struct AvoidanceAgent {
  glm::vec3 position{0.0f, 0.0f, 0.0f};
  glm::vec3 velocity{0.0f, 0.0f, 0.0f};
  glm::vec3 preferred_velocity{0.0f, 0.0f, 0.0f};
  f32 radius = 0.45f;
  f32 max_speed = 4.0f;
  /// Per-agent overrides; negative neighbor_radius uses AvoidanceConfig::neighbor_dist.
  f32 neighbor_radius = -1.0f;
  f32 avoidance_weight = 1.0f;
  u32 group_mask = 0xFFFFFFFFu;
};

struct AvoidanceConfig {
  f32 neighbor_dist = 3.5f;
  f32 time_horizon = 1.5f;
  f32 separation_weight = 2.5f;
  f32 vertical_tolerance = 1.5f;
};

/// Stateless, horizontal (XZ) avoidance; output y is the preferred velocity's y.
class MOSAIC_AI_API LocalAvoidanceSolver {
public:
  /// Resizes `out_velocities` to match `agents` and fills it, limiting each horizontal speed to
  /// max_speed.
  static void ComputeVelocities(std::span<const AvoidanceAgent> agents,
                                std::vector<glm::vec3> &out_velocities,
                                const AvoidanceConfig &cfg = {});
};

} // namespace mosaic::ai
