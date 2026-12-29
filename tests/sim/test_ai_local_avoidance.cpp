#include <doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <vector>

#include <mosaic/ai/crowd_agent.hpp>
#include <mosaic/ai/local_avoidance.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/world.hpp>

using namespace mosaic;

namespace {

glm::vec3 ReferenceBruteForceSingle(std::span<const mosaic::ai::AvoidanceAgent> agents,
                                    std::size_t i, const mosaic::ai::AvoidanceConfig &cfg) {
  const mosaic::ai::AvoidanceAgent &a = agents[i];
  const f32 neighbor_dist_sq = cfg.neighbor_dist * cfg.neighbor_dist;
  const f32 inv_horizon = cfg.time_horizon > 1e-4f ? (1.0f / cfg.time_horizon) : 1.0f;
  glm::vec2 steer(a.preferred_velocity.x, a.preferred_velocity.z);

  for (std::size_t j = 0u; j < agents.size(); ++j) {
    if (i == j)
      continue;
    const mosaic::ai::AvoidanceAgent &b = agents[j];
    if (std::abs(a.position.y - b.position.y) > cfg.vertical_tolerance)
      continue;

    const glm::vec2 rel_pos(b.position.x - a.position.x, b.position.z - a.position.z);
    const f32 dist_sq = glm::dot(rel_pos, rel_pos);
    if (dist_sq > neighbor_dist_sq)
      continue;

    const f32 combined_r = a.radius + b.radius;
    const f32 dist = std::sqrt(dist_sq);
    if (dist < combined_r) {
      glm::vec2 push_dir(1.0f, 0.0f);
      if (dist > 1e-5f) {
        push_dir = -rel_pos / dist;
      } else {
        const f32 angle = static_cast<f32>(i) * 2.3999632f;
        push_dir = glm::vec2(std::cos(angle), std::sin(angle));
      }
      const f32 overlap = (combined_r - dist) * inv_horizon;
      steer += push_dir * (overlap * cfg.separation_weight);
      continue;
    }

    const glm::vec2 rel_vel(a.velocity.x - b.velocity.x, a.velocity.z - b.velocity.z);
    const f32 closing = glm::dot(rel_vel, rel_pos) / dist;
    if (closing <= 0.0f)
      continue;

    const f32 ttc = (dist - combined_r) / closing;
    if (ttc < cfg.time_horizon) {
      const glm::vec2 away = -rel_pos / dist;
      const glm::vec2 tangent(-away.y, away.x);
      const f32 urgency = (cfg.time_horizon - std::max(ttc, 0.0f)) * inv_horizon;
      const f32 side = (rel_vel.x * rel_pos.y - rel_vel.y * rel_pos.x) >= 0.0f ? 1.0f : -1.0f;
      steer += (away * 0.7f + tangent * (0.3f * side)) *
               (urgency * cfg.separation_weight * a.max_speed * 0.5f);
    }
  }

  const f32 speed = glm::length(steer);
  if (speed > a.max_speed && speed > 1e-5f)
    steer = (steer / speed) * a.max_speed;
  return glm::vec3(steer.x, a.preferred_velocity.y, steer.y);
}

} /* namespace */

TEST_SUITE("LocalAvoidance") {

  TEST_CASE("LocalAvoidanceSolver separates overlapping and colliding agents") {
    std::vector<mosaic::ai::AvoidanceAgent> agents(2);
    agents[0].position = glm::vec3(0.0f, 0.0f, 0.0f);
    agents[0].velocity = glm::vec3(2.0f, 0.0f, 0.0f);
    agents[0].preferred_velocity = glm::vec3(2.0f, 0.0f, 0.0f);
    agents[0].radius = 0.5f;
    agents[0].max_speed = 4.0f;

    agents[1].position = glm::vec3(0.5f, 0.0f, 0.0f);
    agents[1].velocity = glm::vec3(-2.0f, 0.0f, 0.0f);
    agents[1].preferred_velocity = glm::vec3(-2.0f, 0.0f, 0.0f);
    agents[1].radius = 0.5f;
    agents[1].max_speed = 4.0f;

    std::vector<glm::vec3> out;
    mosaic::ai::LocalAvoidanceSolver::ComputeVelocities(agents, out);
    REQUIRE(out.size() == 2u);
    /* Overlapping agents should push apart in opposite X directions. */
    CHECK(out[0].x < agents[0].preferred_velocity.x);
    CHECK(out[1].x > agents[1].preferred_velocity.x);
    CHECK(glm::length(glm::vec2(out[0].x, out[0].z)) <= agents[0].max_speed + 1e-4f);
    CHECK(glm::length(glm::vec2(out[1].x, out[1].z)) <= agents[1].max_speed + 1e-4f);
  }

  TEST_CASE("LocalAvoidanceSolver scales to 2000 agents accurately and fast") {
    constexpr std::size_t kAgentCount = 2000u;
    constexpr std::size_t kCols = 50u;
    std::vector<mosaic::ai::AvoidanceAgent> agents(kAgentCount);

    for (std::size_t i = 0u; i < kAgentCount; ++i) {
      const std::size_t col = i % kCols;
      const std::size_t row = i / kCols;
      const f32 jitter_x = (i % 7u == 0u) ? 0.35f : ((i % 3u == 0u) ? -0.2f : 0.0f);
      const f32 jitter_z = (i % 5u == 0u) ? 0.25f : 0.0f;
      agents[i].position = glm::vec3(static_cast<f32>(col) * 1.8f + jitter_x - 45.0f, 0.0f,
                                     static_cast<f32>(row) * 1.8f + jitter_z - 36.0f);
      const f32 vx = (i % 2u == 0u) ? 2.5f : -2.5f;
      const f32 vz = (row % 2u == 0u) ? 1.0f : -1.0f;
      agents[i].velocity = glm::vec3(vx, 0.0f, vz);
      agents[i].preferred_velocity = glm::vec3(vx, 0.0f, vz);
      agents[i].radius = 0.5f;
      agents[i].max_speed = 4.0f;
    }

    /* Place a deliberate overlapping pair across negative coordinates. */
    agents[0].position = glm::vec3(-10.0f, 0.0f, -10.0f);
    agents[1].position = glm::vec3(-9.6f, 0.0f, -10.0f);

    const mosaic::ai::AvoidanceConfig cfg{};
    std::vector<glm::vec3> out;

    /* Warm up thread-local scratch, then time the 2000-agent step. */
    mosaic::ai::LocalAvoidanceSolver::ComputeVelocities(agents, out, cfg);
    const auto t0 = std::chrono::steady_clock::now();
    mosaic::ai::LocalAvoidanceSolver::ComputeVelocities(agents, out, cfg);
    const auto t1 = std::chrono::steady_clock::now();
    const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();

    REQUIRE(out.size() == kAgentCount);
    CHECK(elapsed_ms < 500);

    for (std::size_t i = 0u; i < kAgentCount; ++i) {
      CHECK(std::isfinite(out[i].x));
      CHECK(std::isfinite(out[i].y));
      CHECK(std::isfinite(out[i].z));
      CHECK(glm::length(glm::vec2(out[i].x, out[i].z)) <= agents[i].max_speed + 1e-4f);
    }

    /* Verify exact equivalence against O(N^2) reference on strided samples. */
    for (std::size_t i = 0u; i < kAgentCount; i += 61u) {
      const glm::vec3 expected = ReferenceBruteForceSingle(agents, i, cfg);
      CHECK(glm::length(out[i] - expected) < 1e-4f);
    }
    CHECK(glm::length(out[0] - ReferenceBruteForceSingle(agents, 0u, cfg)) < 1e-4f);
    CHECK(glm::length(out[1] - ReferenceBruteForceSingle(agents, 1u, cfg)) < 1e-4f);
  }

} /* TEST_SUITE("LocalAvoidance") */

TEST_CASE("LocalAvoidance and CrowdAgent guard NaN inputs and detect large-radius neighbors") {
  const f32 nan = std::numeric_limits<f32>::quiet_NaN();

  /* LocalAvoidanceSolver: NaN agent must not produce NaN or poison neighbors. */
  {
    std::vector<ai::AvoidanceAgent> agents(2u);
    agents[0].position = glm::vec3(nan, 0.0f, nan);
    agents[0].velocity = glm::vec3(nan, 0.0f, 0.0f);
    agents[0].preferred_velocity = glm::vec3(nan, 0.0f, 1.0f);
    agents[0].radius = nan;
    agents[0].max_speed = 4.0f;

    agents[1].position = glm::vec3(0.0f, 0.0f, 0.0f);
    agents[1].velocity = glm::vec3(1.0f, 0.0f, 0.0f);
    agents[1].preferred_velocity = glm::vec3(1.0f, 0.0f, 0.0f);
    agents[1].radius = 0.5f;
    agents[1].max_speed = 4.0f;

    std::vector<glm::vec3> out_vel;
    ai::LocalAvoidanceSolver::ComputeVelocities(agents, out_vel);
    REQUIRE(out_vel.size() == 2u);
    for (const glm::vec3 &v : out_vel) {
      CHECK(std::isfinite(v.x));
      CHECK(std::isfinite(v.y));
      CHECK(std::isfinite(v.z));
    }
  }

  /* LocalAvoidanceSolver: overlapping large-radius agents beyond neighbor_dist
     must still be detected and separated. */
  {
    std::vector<ai::AvoidanceAgent> agents(2u);
    agents[0].position = glm::vec3(-3.0f, 0.0f, 0.0f);
    agents[0].radius = 4.0f;
    agents[0].max_speed = 5.0f;
    agents[1].position = glm::vec3(3.0f, 0.0f, 0.0f);
    agents[1].radius = 4.0f;
    agents[1].max_speed = 5.0f;

    std::vector<glm::vec3> out_vel;
    ai::AvoidanceConfig cfg;
    cfg.neighbor_dist = 3.5f;
    ai::LocalAvoidanceSolver::ComputeVelocities(agents, out_vel, cfg);
    REQUIRE(out_vel.size() == 2u);
    CHECK(out_vel[0].x < 0.0f);
    CHECK(out_vel[1].x > 0.0f);
  }

  /* CrowdAvoidanceSystem: NaN guard + large-agent radius neighbor detection. */
  {
    ecs::World world;
    const ecs::Entity bad = world.Create();
    world.Add<ecs::TransformComponent>(bad).position = glm::vec3(nan, 0.0f, nan);
    auto &bad_agent = world.Add<ai::CrowdAgentComponent>(bad);
    bad_agent.preferred_velocity = glm::vec3(nan, 0.0f, 0.0f);
    bad_agent.radius = nan;

    const ecs::Entity big_a = world.Create();
    world.Add<ecs::TransformComponent>(big_a).position = glm::vec3(-3.0f, 0.0f, 0.0f);
    auto &ca = world.Add<ai::CrowdAgentComponent>(big_a);
    ca.radius = 4.0f;
    ca.neighbor_radius = 3.0f;
    ca.max_speed = 5.0f;

    const ecs::Entity big_b = world.Create();
    world.Add<ecs::TransformComponent>(big_b).position = glm::vec3(3.0f, 0.0f, 0.0f);
    auto &cb = world.Add<ai::CrowdAgentComponent>(big_b);
    cb.radius = 4.0f;
    cb.neighbor_radius = 3.0f;
    cb.max_speed = 5.0f;

    ecs::CommandBuffer commands;
    ecs::ResourceContext resources;
    ecs::SystemContext ctx{
        .world = &world,
        .commands = commands,
        .resources = resources,
        .dt = 1.0f / 60.0f,
    };
    ai::CrowdAvoidanceSystem sys;
    sys.Execute(ctx);

    CHECK(std::isfinite(bad_agent.resolved_velocity.x));
    CHECK(std::isfinite(bad_agent.resolved_velocity.y));
    CHECK(std::isfinite(bad_agent.resolved_velocity.z));

    CHECK(std::isfinite(ca.resolved_velocity.x));
    CHECK(std::isfinite(cb.resolved_velocity.x));
    CHECK(ca.resolved_velocity.x < 0.0f);
    CHECK(cb.resolved_velocity.x > 0.0f);
    CHECK(cb.resolved_velocity.x > 0.0f);
  }
}
