#include <doctest.h>

#include <cmath>
#include <cstddef>
#include <memory>
#include <vector>

#include <mosaic/ai/behavior_tree.hpp>
#include <mosaic/ai/behavior_tree_system.hpp>
#include <mosaic/ai/crowd_agent.hpp>
#include <mosaic/ai/navigation.hpp>
#include <mosaic/ecs/command_buffer.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/resource_context.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/ecs/world_hierarchy.hpp>

using namespace mosaic;
using mosaic::ai::BehaviorTree;
using mosaic::ai::BehaviorTreeBuilder;
using mosaic::ai::BehaviorTreeComponent;
using mosaic::ai::BehaviorTreeSystem;
using mosaic::ai::BtContext;
using mosaic::ai::BtStatus;
using mosaic::ai::CrowdAgentComponent;
using mosaic::ai::CrowdAvoidanceSystem;
using mosaic::ai::PerceptionComponent;
using mosaic::ai::PerceptionSystem;
using mosaic::ai::PerceptionTargetComponent;

namespace {

[[nodiscard]] bool IsFiniteVec3(const glm::vec3 &v) noexcept {
  return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

[[nodiscard]] ecs::SystemContext MakeCtx(ecs::World &world, ecs::CommandBuffer &commands,
                                         ecs::ResourceContext &resources, f32 dt) {
  return ecs::SystemContext{&world, commands, resources, dt};
}

} /* namespace */

TEST_SUITE("AiStress") {

  TEST_CASE("256-Agent CrowdAvoidanceSystem antipodal ring stress test") {
    constexpr std::size_t kAgentCount = 256u;
    constexpr f32 kRingRadius = 42.0f;
    constexpr f32 kAgentRadius = 0.45f;
    constexpr f32 kMaxSpeed = 4.0f;
    constexpr f32 kDt = 1.0f / 20.0f;
    constexpr u32 kTicks = 120u;
    constexpr f32 kTwoPi = 6.28318530718f;

    ecs::World world;
    ecs::CommandBuffer commands;
    ecs::ResourceContext resources;
    CrowdAvoidanceSystem crowd_sys;

    std::vector<ecs::Entity> agents;
    std::vector<glm::vec3> goals;
    std::vector<f32> initial_dists;
    agents.reserve(kAgentCount);
    goals.reserve(kAgentCount);
    initial_dists.reserve(kAgentCount);

    for (std::size_t i = 0; i < kAgentCount; ++i) {
      const f32 angle = kTwoPi * static_cast<f32>(i) / static_cast<f32>(kAgentCount);
      const glm::vec3 start(std::cos(angle) * kRingRadius, 0.0f, std::sin(angle) * kRingRadius);
      const glm::vec3 goal(-start.x, 0.0f, -start.z);

      const ecs::Entity e = world.Create();
      auto &tr = world.Add<ecs::TransformComponent>(e);
      tr.position = start;

      auto &ca = world.Add<CrowdAgentComponent>(e);
      ca.radius = kAgentRadius;
      ca.max_speed = kMaxSpeed;
      ca.neighbor_radius = 3.0f;
      ca.avoidance_weight = 1.0f;
      ca.active = true;

      agents.push_back(e);
      goals.push_back(goal);
      initial_dists.push_back(glm::length(goal - start));
    }

    for (u32 tick = 0; tick < kTicks; ++tick) {
      for (std::size_t i = 0; i < kAgentCount; ++i) {
        const auto &tr = world.Get<ecs::TransformComponent>(agents[i]);
        auto &ca = world.Get<CrowdAgentComponent>(agents[i]);
        const glm::vec3 to_goal = goals[i] - tr.position;
        const f32 dist = glm::length(to_goal);
        if (dist > 0.25f) {
          ca.preferred_velocity = (to_goal / dist) * kMaxSpeed;
        } else {
          ca.preferred_velocity = glm::vec3(0.0f);
        }
      }

      ecs::SystemContext ctx = MakeCtx(world, commands, resources, kDt);
      crowd_sys.Execute(ctx);
      commands.Flush(world);

      for (std::size_t i = 0; i < kAgentCount; ++i) {
        const auto &tr = world.Get<ecs::TransformComponent>(agents[i]);
        const auto &ca = world.Get<CrowdAgentComponent>(agents[i]);
        REQUIRE(IsFiniteVec3(tr.position));
        REQUIRE(IsFiniteVec3(ca.resolved_velocity));
        const f32 horiz_speed =
            glm::length(glm::vec2(ca.resolved_velocity.x, ca.resolved_velocity.z));
        CHECK(horiz_speed <= kMaxSpeed + 1e-3f);
      }
    }

    /* Verify minimum separation and substantial progress toward goals. */
    f32 min_pair_dist = F32_MAX;
    for (std::size_t i = 0; i < kAgentCount; ++i) {
      const glm::vec3 pi = world.Get<ecs::TransformComponent>(agents[i]).position;
      const f32 final_dist = glm::length(goals[i] - pi);
      CHECK(final_dist < initial_dists[i] - 10.0f);

      for (std::size_t j = i + 1u; j < kAgentCount; ++j) {
        const glm::vec3 pj = world.Get<ecs::TransformComponent>(agents[j]).position;
        const f32 d = glm::length(glm::vec2(pj.x - pi.x, pj.z - pi.z));
        if (d < min_pair_dist)
          min_pair_dist = d;
      }
    }

    /* Agents must not collapse onto each other; separation stays healthy. */
    CHECK(min_pair_dist >= kAgentRadius * 1.1f);
  }

  TEST_CASE("CrowdAvoidanceSystem resolves direct head-on collision cleanly") {
    ecs::World world;
    ecs::CommandBuffer commands;
    ecs::ResourceContext resources;
    CrowdAvoidanceSystem crowd_sys;

    const ecs::Entity a = world.Create();
    world.Add<ecs::TransformComponent>(a).position = glm::vec3(-4.0f, 0.0f, 0.0f);
    auto &ca = world.Add<CrowdAgentComponent>(a);
    ca.radius = 0.5f;
    ca.max_speed = 4.0f;

    const ecs::Entity b = world.Create();
    world.Add<ecs::TransformComponent>(b).position = glm::vec3(4.0f, 0.0f, 0.0f);
    auto &cb = world.Add<CrowdAgentComponent>(b);
    cb.radius = 0.5f;
    cb.max_speed = 4.0f;

    const glm::vec3 goal_a(4.0f, 0.0f, 0.0f);
    const glm::vec3 goal_b(-4.0f, 0.0f, 0.0f);

    f32 min_sep = F32_MAX;
    for (u32 tick = 0; tick < 80u; ++tick) {
      const glm::vec3 pa = world.Get<ecs::TransformComponent>(a).position;
      const glm::vec3 pb = world.Get<ecs::TransformComponent>(b).position;
      const glm::vec3 da = goal_a - pa;
      const glm::vec3 db = goal_b - pb;
      world.Get<CrowdAgentComponent>(a).preferred_velocity =
          glm::length(da) > 0.2f ? glm::normalize(da) * 4.0f : glm::vec3(0.0f);
      world.Get<CrowdAgentComponent>(b).preferred_velocity =
          glm::length(db) > 0.2f ? glm::normalize(db) * 4.0f : glm::vec3(0.0f);

      ecs::SystemContext ctx = MakeCtx(world, commands, resources, 0.05f);
      crowd_sys.Execute(ctx);

      const glm::vec3 na = world.Get<ecs::TransformComponent>(a).position;
      const glm::vec3 nb = world.Get<ecs::TransformComponent>(b).position;
      REQUIRE(IsFiniteVec3(na));
      REQUIRE(IsFiniteVec3(nb));
      const f32 sep = glm::length(glm::vec2(nb.x - na.x, nb.z - na.z));
      if (sep < min_sep)
        min_sep = sep;
    }

    CHECK(min_sep >= 0.85f);
    CHECK(world.Get<ecs::TransformComponent>(a).position.x > 1.5f);
    CHECK(world.Get<ecs::TransformComponent>(b).position.x < -1.5f);
  }

  TEST_CASE("64-Agent BehaviorTree + PerceptionSystem patrol/chase/forget stress") {
    constexpr std::size_t kAgentCount = 64u;
    constexpr std::size_t kTargetCount = 8u;
    constexpr f32 kDt = 0.1f;
    constexpr u32 kTotalTicks = 60u;

    ecs::World world;
    ecs::CommandBuffer commands;
    ecs::ResourceContext resources;

    PerceptionSystem perception_sys;
    BehaviorTreeSystem bt_sys;

    /* Shared BehaviorTree: chase detected target, otherwise walk to the patrol point. */
    auto shared_tree = std::make_shared<BehaviorTree>(
        BehaviorTreeBuilder()
            .Selector()
            .Sequence()
            .Condition([](BtContext &ctx) {
              const auto &p = ctx.world->Get<PerceptionComponent>(ctx.entity);
              return p.detected_target != ecs::InvalidEntity;
            })
            .Action([](BtContext &ctx) {
              const auto &p = ctx.world->Get<PerceptionComponent>(ctx.entity);
              auto &tr = ctx.world->Get<ecs::TransformComponent>(ctx.entity);
              const glm::vec3 to_target = p.last_known_target_pos - tr.position;
              const f32 dist = glm::length(to_target);
              if (dist > 0.5f) {
                tr.position += (to_target / dist) * (2.5f * ctx.dt);
              }
              const i32 chases = ctx.blackboard->Get<i32>("chase_ticks", 0);
              ctx.blackboard->Set<i32>("chase_ticks", chases + 1);
              ctx.blackboard->Set<bool>("ever_chased", true);
              return BtStatus::Running;
            })
            .End()
            .Action([](BtContext &ctx) {
              auto &tr = ctx.world->Get<ecs::TransformComponent>(ctx.entity);
              const glm::vec3 patrol_pos =
                  ctx.blackboard->Get<glm::vec3>("patrol_pos", tr.position);
              const glm::vec3 to_patrol = patrol_pos - tr.position;
              const f32 dist = glm::length(to_patrol);
              if (dist > 0.25f) {
                tr.position += (to_patrol / dist) * (1.0f * ctx.dt);
              }
              const i32 patrols = ctx.blackboard->Get<i32>("patrol_ticks", 0);
              ctx.blackboard->Set<i32>("patrol_ticks", patrols + 1);
              if (ctx.blackboard->Get<bool>("ever_chased", false)) {
                ctx.blackboard->Set<bool>("resumed_patrol", true);
              }
              return BtStatus::Success;
            })
            .End()
            .Build());

    /* Spawn 64 AI agents in a 16x4 formation facing -Z (identity rotation). */
    std::vector<ecs::Entity> agents;
    agents.reserve(kAgentCount);
    for (std::size_t i = 0; i < kAgentCount; ++i) {
      const f32 x = static_cast<f32>(i % 16u) * 2.0f;
      const f32 z = static_cast<f32>(i / 16u) * 2.0f;
      const ecs::Entity e = world.Create();

      auto &tr = world.Add<ecs::TransformComponent>(e);
      tr.position = glm::vec3(x, 0.0f, z);

      auto &perc = world.Add<PerceptionComponent>(e);
      perc.sight_range = 18.0f;
      perc.sight_half_angle_rad = 1.04719755f; /* 60 deg */
      perc.hearing_range = 8.0f;
      perc.team_id = 1u;
      perc.target_team_mask = 1u << 0u;
      perc.memory_duration = 1.0f;

      auto &bt = world.Add<BehaviorTreeComponent>(e);
      bt.tree = shared_tree;
      bt.blackboard.Set<glm::vec3>("patrol_pos", {x, 0.0f, z - 1.5f});

      agents.push_back(e);
    }

    /* Spawn 8 intruder targets on team 0, initially far out of range. */
    std::vector<ecs::Entity> targets;
    targets.reserve(kTargetCount);
    for (std::size_t i = 0; i < kTargetCount; ++i) {
      const ecs::Entity t = world.Create();
      auto &tr = world.Add<ecs::TransformComponent>(t);
      tr.position = glm::vec3(500.0f + static_cast<f32>(i) * 4.0f, 0.0f, 500.0f);
      auto &pt = world.Add<PerceptionTargetComponent>(t);
      pt.team_id = 0u;
      pt.noise_radius = 0.0f;
      pt.detectable = true;
      targets.push_back(t);
    }

    for (u32 tick = 0; tick < kTotalTicks; ++tick) {
      if (tick == 15u) {
        /* Move targets directly ahead (-Z) of the agent formation within sight. */
        for (std::size_t i = 0; i < kTargetCount; ++i) {
          auto &tr = world.Get<ecs::TransformComponent>(targets[i]);
          tr.position = glm::vec3(static_cast<f32>(i) * 4.0f + 1.0f, 0.0f, -6.0f);
          world.Get<PerceptionTargetComponent>(targets[i]).noise_radius = 2.0f;
        }
      } else if (tick == 35u) {
        /* Retreat targets out of sight and silence them so agents forget. */
        for (std::size_t i = 0; i < kTargetCount; ++i) {
          auto &tr = world.Get<ecs::TransformComponent>(targets[i]);
          tr.position = glm::vec3(500.0f + static_cast<f32>(i) * 4.0f, 0.0f, 500.0f);
          world.Get<PerceptionTargetComponent>(targets[i]).noise_radius = 0.0f;
        }
      }

      ecs::SystemContext ctx = MakeCtx(world, commands, resources, kDt);
      perception_sys.Execute(ctx);
      bt_sys.Execute(ctx);
      commands.Flush(world);

      if (tick == 20u) {
        /* Mid-chase: all agents should have acquired a target. */
        u32 detected_count = 0u;
        for (ecs::Entity e : agents) {
          if (world.Get<PerceptionComponent>(e).detected_target != ecs::InvalidEntity) {
            ++detected_count;
          }
        }
        CHECK(detected_count == kAgentCount);
      }
    }

    for (ecs::Entity e : agents) {
      const auto &tr = world.Get<ecs::TransformComponent>(e);
      const auto &perc = world.Get<PerceptionComponent>(e);
      const auto &bt = world.Get<BehaviorTreeComponent>(e);

      REQUIRE(IsFiniteVec3(tr.position));
      /* Target memory (1.0s) expired during ticks 35..59 (2.5s). */
      CHECK(perc.detected_target == ecs::InvalidEntity);
      CHECK_FALSE(perc.has_line_of_sight);
      CHECK(perc.time_since_seen > perc.memory_duration);

      CHECK(bt.blackboard.Get<i32>("patrol_ticks", 0) > 0);
      CHECK(bt.blackboard.Get<i32>("chase_ticks", 0) > 0);
      CHECK(bt.blackboard.Get<bool>("ever_chased", false));
      CHECK(bt.blackboard.Get<bool>("resumed_patrol", false));
    }
  }

  TEST_CASE("PerceptionSystem handles acoustic detection and team filtering") {
    ecs::World world;
    ecs::CommandBuffer commands;
    ecs::ResourceContext resources;
    PerceptionSystem perception_sys;

    const ecs::Entity guard = world.Create();
    world.Add<ecs::TransformComponent>(guard).position = glm::vec3(0.0f);
    auto &perc = world.Add<PerceptionComponent>(guard);
    perc.sight_range = 15.0f;
    perc.sight_half_angle_rad = 0.78539816f;
    perc.hearing_range = 6.0f;
    perc.team_id = 1u;
    perc.target_team_mask = 1u << 0u;
    perc.memory_duration = 1.0f;

    /* Friendly entity directly ahead must be ignored. */
    const ecs::Entity ally = world.Create();
    world.Add<ecs::TransformComponent>(ally).position = glm::vec3(0.0f, 0.0f, -4.0f);
    auto &ally_t = world.Add<PerceptionTargetComponent>(ally);
    ally_t.team_id = 1u;
    ally_t.noise_radius = 10.0f;
    ally_t.detectable = true;

    /* Enemy behind guard (+Z) outside FOV, audible via noise_radius. */
    const ecs::Entity enemy = world.Create();
    world.Add<ecs::TransformComponent>(enemy).position = glm::vec3(0.0f, 0.0f, 8.0f);
    auto &enemy_t = world.Add<PerceptionTargetComponent>(enemy);
    enemy_t.team_id = 0u;
    enemy_t.noise_radius = 3.0f; /* 6 + 3 = 9 >= 8 */
    enemy_t.detectable = true;

    ecs::SystemContext ctx = MakeCtx(world, commands, resources, 0.1f);
    perception_sys.Execute(ctx);

    const auto &after = world.Get<PerceptionComponent>(guard);
    CHECK(after.detected_target == enemy);
    CHECK_FALSE(after.has_line_of_sight);
    CHECK(after.time_since_seen == doctest::Approx(0.0f));
    CHECK(after.last_known_target_pos.z == doctest::Approx(8.0f));
  }

  TEST_CASE("PerceptionSystem uses world poses of sensors and targets with a parent") {
    ecs::World world;
    ecs::CommandBuffer commands;
    ecs::ResourceContext resources;
    PerceptionSystem perception_sys;

    /* The body stands at x = 100 and faces +Z, so its head does too. */
    const ecs::Entity body = world.Create();
    auto &body_tr = world.Add<ecs::TransformComponent>(body);
    body_tr.position = glm::vec3(100.0f, 0.0f, 0.0f);
    body_tr.rotation = glm::angleAxis(glm::radians(180.0f), glm::vec3(0.0f, 1.0f, 0.0f));
    const ecs::Entity head = world.Create();
    world.Add<ecs::TransformComponent>(head).position = glm::vec3(0.0f, 1.0f, 0.0f);
    world.Add<PerceptionComponent>(head).target_team_mask = 1u;
    world::SetParent(world, head, body);

    const ecs::Entity vehicle = world.Create();
    world.Add<ecs::TransformComponent>(vehicle).position = glm::vec3(100.0f, 0.0f, 5.0f);
    const ecs::Entity rider = world.Create();
    world.Add<ecs::TransformComponent>(rider).position = glm::vec3(0.0f, 1.0f, 0.0f);
    world.Add<PerceptionTargetComponent>(rider);
    world::SetParent(world, rider, vehicle);

    /* Close to the head only in local coordinates. */
    const ecs::Entity decoy = world.Create();
    world.Add<ecs::TransformComponent>(decoy).position = glm::vec3(0.0f, 1.0f, -2.0f);
    world.Add<PerceptionTargetComponent>(decoy);

    ecs::SystemContext ctx = MakeCtx(world, commands, resources, 0.1f);
    perception_sys.Execute(ctx);

    const auto &after = world.Get<PerceptionComponent>(head);
    CHECK(after.detected_target == rider);
    CHECK(after.has_line_of_sight);
    CHECK(after.last_known_target_pos.x == doctest::Approx(100.0f));
  }

} /* TEST_SUITE("AiStress") */
