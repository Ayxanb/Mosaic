#include "fps_sentinels.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

#include <glm/gtc/quaternion.hpp>

#include <mosaic/ai/crowd_agent.hpp>
#include <mosaic/ai/navigation.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/system.hpp>
#include <mosaic/physics/components.hpp>

namespace fps_sample {

namespace {

constexpr f32 kArenaLimit = 16.2f;

void MoveTo(mosaic::ai::NavMeshAgentComponent &agent, glm::vec3 goal, f32 speed) {
  goal.x = std::clamp(goal.x, -kArenaLimit, kArenaLimit);
  goal.z = std::clamp(goal.z, -kArenaLimit, kArenaLimit);
  agent.speed = speed;
  /* A new path only when the goal has moved, so a steady goal is not repathed every tick. */
  if (!agent.has_target || glm::distance(agent.target, goal) > 0.5f) {
    agent.SetTarget(goal);
  }
}

[[nodiscard]] glm::vec3 Flat(glm::vec3 v) { return {v.x, 0.0f, v.z}; }

/* Carries the drone between the navmesh, which it navigates on, and its hover height. */
class SentinelGroundSystem final : public mosaic::ecs::System {
public:
  [[nodiscard]] mosaic::ecs::SystemDescription Describe() const override {
    return {
        .name = "fps_sample.sentinel_ground",
        .reads = mosaic::ecs::ComponentIds<SentinelBotComponent>(),
        .writes = mosaic::ecs::ComponentIds<mosaic::ecs::TransformComponent>(),
        .before = {"mosaic.ai.navigation"},
    };
  }

  void Execute(mosaic::ecs::SystemContext &ctx) override {
    for (auto [e, bot, tr] :
         ctx.world->View<const SentinelBotComponent, mosaic::ecs::TransformComponent>()) {
      (void)e;
      tr.position.y = bot.ground_y;
    }
  }
};

/* Lifts the drone back to its hover height and faces it along its heading. */
class SentinelPoseSystem final : public mosaic::ecs::System {
public:
  [[nodiscard]] mosaic::ecs::SystemDescription Describe() const override {
    return {
        .name = "fps_sample.sentinel_pose",
        .reads = mosaic::ecs::ComponentIds<mosaic::ai::PerceptionComponent,
                                           mosaic::ai::CrowdAgentComponent>(),
        .writes =
            mosaic::ecs::ComponentIds<SentinelBotComponent, mosaic::ecs::TransformComponent>(),
        .after = {"mosaic.ai.crowd_avoidance"},
    };
  }

  void Execute(mosaic::ecs::SystemContext &ctx) override {
    for (auto [e, bot, perc, agent, tr] :
         ctx.world
             ->View<SentinelBotComponent, const mosaic::ai::PerceptionComponent,
                    const mosaic::ai::CrowdAgentComponent, mosaic::ecs::TransformComponent>()) {
      (void)e;
      bot.hover_phase += ctx.dt * 3.2f;
      bot.alerted = perc.detected_target != mosaic::ecs::InvalidEntity;
      bot.ground_y = tr.position.y;
      tr.position.y = bot.ground_y + kSentinelHeight + std::sin(bot.hover_phase) * 0.14f;

      const glm::vec3 look_dir =
          Flat(bot.alerted ? perc.last_known_target_pos - tr.position : agent.resolved_velocity);
      if (glm::dot(look_dir, look_dir) > 1e-4f) {
        const f32 yaw = std::atan2(-look_dir.x, -look_dir.z);
        tr.rotation = glm::angleAxis(yaw, glm::vec3(0.0f, 1.0f, 0.0f));
      }
      tr.dirty = true;
    }
  }
};

} /* namespace */

std::shared_ptr<mosaic::ai::BehaviorTree> MakeSentinelBehaviorTree(const SentinelTuning &tuning) {
  using mosaic::ai::BtContext;
  using mosaic::ai::BtStatus;
  using mosaic::ai::NavMeshAgentComponent;
  using mosaic::ai::PerceptionComponent;
  using mosaic::ecs::TransformComponent;

  const f32 patrol = tuning.patrol_speed;
  const f32 chase = tuning.chase_speed;
  const f32 standoff = tuning.standoff;

  mosaic::ai::BehaviorTreeBuilder builder;
  builder.Selector();

  builder.Sequence()
      .Condition([](BtContext &ctx) {
        return ctx.world->Get<SentinelBotComponent>(ctx.entity).scatter_timer > 0.0f;
      })
      .Action([chase](BtContext &ctx) {
        auto &bot = ctx.world->Get<SentinelBotComponent>(ctx.entity);
        const glm::vec3 pos = ctx.world->Get<TransformComponent>(ctx.entity).position;
        bot.scatter_timer = std::max(0.0f, bot.scatter_timer - ctx.dt);
        MoveTo(ctx.world->Get<NavMeshAgentComponent>(ctx.entity), pos + bot.scatter_dir * 4.0f,
               chase * 1.35f);
        return BtStatus::Running;
      })
      .End();

  builder.Sequence()
      .Condition([](BtContext &ctx) {
        return ctx.world->Get<PerceptionComponent>(ctx.entity).detected_target !=
               mosaic::ecs::InvalidEntity;
      })
      .Action([patrol, chase, standoff](BtContext &ctx) {
        const glm::vec3 target =
            ctx.world->Get<PerceptionComponent>(ctx.entity).last_known_target_pos;
        const glm::vec3 pos = ctx.world->Get<TransformComponent>(ctx.entity).position;
        auto &agent = ctx.world->Get<NavMeshAgentComponent>(ctx.entity);
        const glm::vec3 to = Flat(target - pos);
        const f32 dist = glm::length(to);
        const glm::vec3 dir = dist > 1e-4f ? to / dist : glm::vec3(0.0f, 0.0f, -1.0f);
        if (dist > standoff + 0.35f) {
          MoveTo(agent, target, chase);
        } else if (dist < standoff - 0.55f) {
          MoveTo(agent, pos - dir * 2.0f, patrol * 0.85f);
        } else {
          MoveTo(agent, pos + glm::vec3(-dir.z, 0.0f, dir.x) * 2.0f, patrol * 0.65f);
        }
        return BtStatus::Running;
      })
      .End();

  builder.Action([patrol](BtContext &ctx) {
    auto &bot = ctx.world->Get<SentinelBotComponent>(ctx.entity);
    const glm::vec3 pos = ctx.world->Get<TransformComponent>(ctx.entity).position;
    if (glm::length(Flat(bot.waypoints[bot.current_waypoint] - pos)) < 0.85f) {
      bot.current_waypoint = (bot.current_waypoint + 1u) % static_cast<u32>(bot.waypoints.size());
    }
    MoveTo(ctx.world->Get<NavMeshAgentComponent>(ctx.entity), bot.waypoints[bot.current_waypoint],
           patrol);
    return BtStatus::Running;
  });

  builder.End();
  return std::make_shared<mosaic::ai::BehaviorTree>(builder.Build());
}

mosaic::Result<mosaic::ai::TiledNavMesh> BuildArenaNavMesh(const mosaic::ecs::World &world) {
  std::vector<glm::vec3> vertices;
  std::vector<u32> indices;
  for (auto [e, col, rb, wt] :
       world.View<const mosaic::ecs::ColliderComponent, const mosaic::ecs::RigidbodyComponent,
                  const mosaic::ecs::WorldTransformComponent>()) {
    (void)e;
    if (col.shape != mosaic::ecs::ColliderShape::Box || col.is_trigger || rb.is_sensor ||
        rb.motion_type != mosaic::ecs::MotionType::Static) {
      continue;
    }
    const u32 base = static_cast<u32>(vertices.size());
    for (u32 corner = 0u; corner < 8u; ++corner) {
      const glm::vec3 sign{(corner & 1u) != 0u ? 1.0f : -1.0f, (corner & 2u) != 0u ? 1.0f : -1.0f,
                           (corner & 4u) != 0u ? 1.0f : -1.0f};
      vertices.emplace_back(wt.world * glm::vec4(col.offset + sign * col.half_extents, 1.0f));
    }
    /* Two triangles per face, counter-clockwise seen from outside. */
    constexpr std::array<u32, 36> kBoxTriangles = {
        2, 6, 7, 2, 7, 3, /* +y */ 0, 1, 5, 0, 5, 4, /* -y */
        1, 3, 7, 1, 7, 5, /* +x */ 0, 4, 6, 0, 6, 2, /* -x */
        4, 5, 7, 4, 7, 6, /* +z */ 0, 2, 3, 0, 3, 1 /* -z */};
    for (const u32 index : kBoxTriangles) {
      indices.push_back(base + index);
    }
  }

  mosaic::ai::TiledNavMeshConfig config{};
  config.world_bounds = {.min = {-18.0f, -1.0f, -18.0f}, .max = {18.0f, 6.0f, 18.0f}};
  config.build.cell_height = 0.1f;
  config.build.walkable_climb = 0.35f; /* the arena stairs rise 0.3 per step */
  MOSAIC_TRY_ASSIGN(mosaic::ai::TiledNavMesh mesh, mosaic::ai::TiledNavMesh::Create(config));
  mesh.SetStaticGeometry(std::move(vertices), std::move(indices));
  /* Drones go around the boost pad, and drop off the back of both decks instead of walking all the
     way round by the stairs and the ramp. */
  (void)mesh.AddObstacle({.box = {.min = {-1.3f, -0.5f, 4.2f}, .max = {1.3f, 1.0f, 6.8f}}});
  for (const f32 x : {-11.8f, 11.8f}) {
    (void)mesh.AddOffMeshLink({.start = {x, 1.8f, -7.4f},
                               .end = {x, 0.0f, -9.0f},
                               .bidirectional = false,
                               .area = mosaic::ai::NavArea::Jump,
                               .flags = mosaic::ai::NavPolyFlags::Jump});
  }
  mesh.RebuildAllSync();
  return mesh;
}

mosaic::VoidResult RegisterSentinelSystems(mosaic::ecs::EcsRuntime &runtime) {
  MOSAIC_TRY(runtime.RegisterSystem(std::make_unique<SentinelGroundSystem>()));
  return runtime.RegisterSystem(std::make_unique<SentinelPoseSystem>());
}

} /* namespace fps_sample */
