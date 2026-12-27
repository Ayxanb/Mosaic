#include <doctest.h>

#include <mosaic/core/jobsystem.hpp>
#include <mosaic/ecs/resource_id.hpp>
#include <mosaic/ecs/system_scheduler.hpp>

#include <string>
#include <vector>

using namespace mosaic;

/* The scheduler derives its execution graph from declared accesses - a linear
   dataflow chain plus parallel branches - with no hand-maintained ordering
   list. GPU-free; synthetic component ids (equality-only semantics, matching
   test_review_fixes.cpp). */

namespace {

struct GraphSystem : ecs::System {
  std::string label;
  std::vector<ecs::ComponentId> reads, writes;
  std::vector<ecs::ResourceId> read_resources, write_resources;

  GraphSystem(std::string l, std::vector<ecs::ComponentId> r = {},
              std::vector<ecs::ComponentId> w = {}, std::vector<ecs::ResourceId> rr = {},
              std::vector<ecs::ResourceId> wr = {})
      : label(std::move(l)), reads(std::move(r)), writes(std::move(w)),
        read_resources(std::move(rr)), write_resources(std::move(wr)) {}

  [[nodiscard]] ecs::SystemDescription Describe() const override {
    return {.name = label,
            .phase = ecs::SystemPhase::Update,
            .reads = reads,
            .writes = writes,
            .read_resources = read_resources,
            .write_resources = write_resources};
  }
  void Execute(ecs::SystemContext &) override {}
};

u32 LayerOf(const ecs::SystemScheduler &sched, ecs::SystemDomain d, ecs::SystemPhase p,
            std::string_view name) {
  u32 layer = 0;
  for (const auto &group : sched.ExecutionLayers(d, p)) {
    for (u32 node : group)
      if (sched.SystemNameAt(node) == name)
        return layer;
    ++layer;
  }
  return U32_MAX;
}

/* Component ids used by the dataflow chain. */
constexpr ecs::ComponentId kCharacterInput = 1101;
constexpr ecs::ComponentId kCharacterController = 1102;
constexpr ecs::ComponentId kRootMotion = 1103;
constexpr ecs::ComponentId kTransform = 1104;
constexpr ecs::ComponentId kWorldTransform = 1105;
constexpr ecs::ComponentId kWorldBounds = 1106;

/* Resource ids for the render half of the chain. */
struct RenderFrameTag {};
struct VisibilityFrameTag {};
struct RenderGraphTag {};

} /* namespace */

TEST_CASE("Scheduler: derives a dataflow chain from declared accesses") {
  REQUIRE(jobsystem::Initialize(2));
  ecs::World s;
  ecs::ResourceContext resources;
  resources.Set<ecs::World>(&s);
  ecs::SystemScheduler sched;

  REQUIRE(sched
              .Register(std::make_unique<GraphSystem>(
                  "InputSystem", std::vector<ecs::ComponentId>{},
                  std::vector<ecs::ComponentId>{kCharacterInput}, std::vector<ecs::ResourceId>{},
                  std::vector<ecs::ResourceId>{}))
              .has_value());
  REQUIRE(sched
              .Register(std::make_unique<GraphSystem>(
                  "CharacterSystem", std::vector<ecs::ComponentId>{kCharacterInput},
                  std::vector<ecs::ComponentId>{kCharacterController},
                  std::vector<ecs::ResourceId>{}, std::vector<ecs::ResourceId>{}))
              .has_value());
  REQUIRE(sched
              .Register(std::make_unique<GraphSystem>(
                  "AnimationSystem", std::vector<ecs::ComponentId>{kCharacterController},
                  std::vector<ecs::ComponentId>{kRootMotion}, std::vector<ecs::ResourceId>{},
                  std::vector<ecs::ResourceId>{}))
              .has_value());
  REQUIRE(sched
              .Register(std::make_unique<GraphSystem>(
                  "PhysicsSystem", std::vector<ecs::ComponentId>{kCharacterController},
                  std::vector<ecs::ComponentId>{kTransform}, std::vector<ecs::ResourceId>{},
                  std::vector<ecs::ResourceId>{}))
              .has_value());
  REQUIRE(sched
              .Register(std::make_unique<GraphSystem>(
                  "TransformSystem", std::vector<ecs::ComponentId>{kTransform},
                  std::vector<ecs::ComponentId>{kWorldTransform}, std::vector<ecs::ResourceId>{},
                  std::vector<ecs::ResourceId>{}))
              .has_value());
  REQUIRE(sched
              .Register(std::make_unique<GraphSystem>(
                  "AABBSystem", std::vector<ecs::ComponentId>{kWorldTransform},
                  std::vector<ecs::ComponentId>{kWorldBounds}, std::vector<ecs::ResourceId>{},
                  std::vector<ecs::ResourceId>{}))
              .has_value());
  REQUIRE(sched
              .Register(std::make_unique<GraphSystem>(
                  "RenderExtractSystem", std::vector<ecs::ComponentId>{kWorldBounds},
                  std::vector<ecs::ComponentId>{}, std::vector<ecs::ResourceId>{},
                  std::vector<ecs::ResourceId>{ecs::ResourceIdFor<RenderFrameTag>()}))
              .has_value());
  REQUIRE(sched
              .Register(std::make_unique<GraphSystem>(
                  "RenderCullingSystem", std::vector<ecs::ComponentId>{},
                  std::vector<ecs::ComponentId>{},
                  std::vector<ecs::ResourceId>{ecs::ResourceIdFor<RenderFrameTag>()},
                  std::vector<ecs::ResourceId>{ecs::ResourceIdFor<VisibilityFrameTag>()}))
              .has_value());
  REQUIRE(sched
              .Register(std::make_unique<GraphSystem>(
                  "RenderSystem", std::vector<ecs::ComponentId>{}, std::vector<ecs::ComponentId>{},
                  std::vector<ecs::ResourceId>{ecs::ResourceIdFor<VisibilityFrameTag>()},
                  std::vector<ecs::ResourceId>{ecs::ResourceIdFor<RenderGraphTag>()}))
              .has_value());
  REQUIRE(sched.Build().has_value());

  const ecs::SystemDomain d = ecs::SystemDomain::Simulation;
  const ecs::SystemPhase p = ecs::SystemPhase::Update;
  const u32 l_input = LayerOf(sched, d, p, "InputSystem");
  const u32 l_char = LayerOf(sched, d, p, "CharacterSystem");
  const u32 l_anim = LayerOf(sched, d, p, "AnimationSystem");
  const u32 l_physics = LayerOf(sched, d, p, "PhysicsSystem");
  const u32 l_transform = LayerOf(sched, d, p, "TransformSystem");
  const u32 l_aabb = LayerOf(sched, d, p, "AABBSystem");
  const u32 l_extract = LayerOf(sched, d, p, "RenderExtractSystem");
  const u32 l_cull = LayerOf(sched, d, p, "RenderCullingSystem");
  const u32 l_render = LayerOf(sched, d, p, "RenderSystem");

  /* Every writer precedes its reader(s), strictly down the chain. */
  REQUIRE(l_input != U32_MAX);
  CHECK(l_input < l_char);
  CHECK(l_char < l_anim);
  CHECK(l_char < l_physics); /* PhysicsSystem also reads CharacterController */
  CHECK(l_anim < l_aabb);    /* via the chain */
  CHECK(l_physics < l_transform);
  CHECK(l_transform < l_aabb);
  CHECK(l_aabb < l_extract);
  CHECK(l_extract < l_cull);
  CHECK(l_cull < l_render);
}

TEST_CASE("Scheduler: disjoint systems share one parallel layer; writers serialize") {
  REQUIRE(jobsystem::Initialize(2));
  ecs::World s;
  ecs::ResourceContext resources;
  resources.Set<ecs::World>(&s);
  ecs::SystemScheduler sched;

  /* The parallel branches: Audio/AI/Gameplay/UIInput - fully disjoint. */
  REQUIRE(
      sched
          .Register(std::make_unique<GraphSystem>(
              "AudioSystem", std::vector<ecs::ComponentId>{}, std::vector<ecs::ComponentId>{1401},
              std::vector<ecs::ResourceId>{}, std::vector<ecs::ResourceId>{}))
          .has_value());
  REQUIRE(sched
              .Register(std::make_unique<GraphSystem>(
                  "AISystem", std::vector<ecs::ComponentId>{}, std::vector<ecs::ComponentId>{1402},
                  std::vector<ecs::ResourceId>{}, std::vector<ecs::ResourceId>{}))
              .has_value());
  REQUIRE(sched
              .Register(std::make_unique<GraphSystem>(
                  "GameplaySystem", std::vector<ecs::ComponentId>{},
                  std::vector<ecs::ComponentId>{1403}, std::vector<ecs::ResourceId>{},
                  std::vector<ecs::ResourceId>{}))
              .has_value());
  REQUIRE(
      sched
          .Register(std::make_unique<GraphSystem>(
              "UIInputSystem", std::vector<ecs::ComponentId>{}, std::vector<ecs::ComponentId>{1404},
              std::vector<ecs::ResourceId>{}, std::vector<ecs::ResourceId>{}))
          .has_value());
  /* A write-write pair on the same component must serialize (registration
   * order). */
  REQUIRE(sched
              .Register(std::make_unique<GraphSystem>(
                  "WriterA", std::vector<ecs::ComponentId>{}, std::vector<ecs::ComponentId>{1500},
                  std::vector<ecs::ResourceId>{}, std::vector<ecs::ResourceId>{}))
              .has_value());
  REQUIRE(sched
              .Register(std::make_unique<GraphSystem>(
                  "WriterB", std::vector<ecs::ComponentId>{}, std::vector<ecs::ComponentId>{1500},
                  std::vector<ecs::ResourceId>{}, std::vector<ecs::ResourceId>{}))
              .has_value());
  REQUIRE(sched.Build().has_value());

  const ecs::SystemDomain d = ecs::SystemDomain::Simulation;
  const ecs::SystemPhase p = ecs::SystemPhase::Update;

  const u32 l_audio = LayerOf(sched, d, p, "AudioSystem");
  const u32 l_ai = LayerOf(sched, d, p, "AISystem");
  const u32 l_game = LayerOf(sched, d, p, "GameplaySystem");
  const u32 l_ui = LayerOf(sched, d, p, "UIInputSystem");
  const u32 l_wa = LayerOf(sched, d, p, "WriterA");
  const u32 l_wb = LayerOf(sched, d, p, "WriterB");

  /* All four disjoint branches in one layer. */
  CHECK(l_audio == l_ai);
  CHECK(l_ai == l_game);
  CHECK(l_game == l_ui);

  /* The write-write pair is serialized by the deterministic tie-break. */
  CHECK(l_wa != l_wb);
  CHECK(l_wa < l_wb);
}
