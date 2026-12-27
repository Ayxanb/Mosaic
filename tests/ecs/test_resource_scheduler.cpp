#include <doctest.h>

#include <mosaic/core/jobsystem.hpp>
#include <mosaic/ecs/resource_id.hpp>
#include <mosaic/ecs/system_scheduler.hpp>

#include <mutex>
#include <string>
#include <vector>

using namespace mosaic;

/* Resource dependencies enter the same scheduler graph as component
   dependencies. Synthetic ids follow the raw-u32 precedent of
   test_review_fixes.cpp. GPU-free. */

namespace {

std::vector<std::string> g_log;
std::mutex g_log_mutex;

struct RecordingSystem : ecs::System {
  std::string label;
  std::vector<ecs::ComponentId> reads, writes;
  std::vector<ecs::ResourceId> read_resources, write_resources;
  ecs::SystemDomain domain = ecs::SystemDomain::Simulation;

  RecordingSystem(std::string l, std::vector<ecs::ComponentId> r = {},
                  std::vector<ecs::ComponentId> w = {}, std::vector<ecs::ResourceId> rr = {},
                  std::vector<ecs::ResourceId> wr = {},
                  ecs::SystemDomain dom = ecs::SystemDomain::Simulation)
      : label(std::move(l)), reads(std::move(r)), writes(std::move(w)),
        read_resources(std::move(rr)), write_resources(std::move(wr)), domain(dom) {}

  [[nodiscard]] ecs::SystemDescription Describe() const override {
    return {.name = label,
            .phase = ecs::SystemPhase::Update,
            .domain = domain,
            .reads = reads,
            .writes = writes,
            .read_resources = read_resources,
            .write_resources = write_resources};
  }
  void Execute(ecs::SystemContext &) override {
    const std::scoped_lock lock(g_log_mutex);
    g_log.push_back(label);
  }
};

ecs::SystemContext MakeSysContext(ecs::World &s, ecs::ResourceContext &resources) {
  static ecs::CommandBuffer commands;
  return ecs::SystemContext{&s, commands, resources, 0.016f, 0.008f, 0};
}

u32 IndexOf(const char *label) {
  for (u32 i = 0; i < g_log.size(); ++i)
    if (g_log[i] == label)
      return i;
  return U32_MAX;
}

} /* namespace */

TEST_CASE("Scheduler: resource write->read orders the pair") {
  REQUIRE(jobsystem::Initialize(2));
  ecs::World s;
  ecs::ResourceContext resources;
  resources.Set<ecs::World>(&s);
  ecs::SystemContext ctx = MakeSysContext(s, resources);
  ecs::SystemScheduler sched;
  g_log.clear();

  REQUIRE(sched
              .Register(std::make_unique<RecordingSystem>(
                  "B_reads", std::vector<ecs::ComponentId>{}, std::vector<ecs::ComponentId>{},
                  std::vector<ecs::ResourceId>{101}, std::vector<ecs::ResourceId>{}))
              .has_value());
  REQUIRE(sched
              .Register(std::make_unique<RecordingSystem>(
                  "A_writes", std::vector<ecs::ComponentId>{}, std::vector<ecs::ComponentId>{},
                  std::vector<ecs::ResourceId>{}, std::vector<ecs::ResourceId>{101}))
              .has_value());
  REQUIRE(sched.Build().has_value());
  REQUIRE(sched.Run(ecs::SystemDomain::Simulation, ecs::SystemPhase::Update, ctx).has_value());

  CHECK(IndexOf("A_writes") != U32_MAX);
  CHECK(IndexOf("B_reads") != U32_MAX);
  CHECK(IndexOf("A_writes") < IndexOf("B_reads")); /* writer must run first */
}

TEST_CASE("Scheduler: resource write->write tie breaks by registration order") {
  REQUIRE(jobsystem::Initialize(2));
  ecs::World s;
  ecs::ResourceContext resources;
  resources.Set<ecs::World>(&s);
  ecs::SystemContext ctx = MakeSysContext(s, resources);
  ecs::SystemScheduler sched;
  g_log.clear();

  REQUIRE(sched
              .Register(std::make_unique<RecordingSystem>(
                  "W1", std::vector<ecs::ComponentId>{}, std::vector<ecs::ComponentId>{},
                  std::vector<ecs::ResourceId>{}, std::vector<ecs::ResourceId>{102}))
              .has_value());
  REQUIRE(sched
              .Register(std::make_unique<RecordingSystem>(
                  "W2", std::vector<ecs::ComponentId>{}, std::vector<ecs::ComponentId>{},
                  std::vector<ecs::ResourceId>{}, std::vector<ecs::ResourceId>{102}))
              .has_value());
  REQUIRE(sched.Build().has_value());
  REQUIRE(sched.Run(ecs::SystemDomain::Simulation, ecs::SystemPhase::Update, ctx).has_value());

  CHECK(IndexOf("W1") < IndexOf("W2")); /* deterministic: registration order */
}

TEST_CASE("Scheduler: resource read+read stays independent") {
  REQUIRE(jobsystem::Initialize(2));
  ecs::World s;
  ecs::ResourceContext resources;
  resources.Set<ecs::World>(&s);
  ecs::SystemContext ctx = MakeSysContext(s, resources);
  ecs::SystemScheduler sched;
  g_log.clear();

  REQUIRE(sched
              .Register(std::make_unique<RecordingSystem>(
                  "R1", std::vector<ecs::ComponentId>{}, std::vector<ecs::ComponentId>{},
                  std::vector<ecs::ResourceId>{103}, std::vector<ecs::ResourceId>{}))
              .has_value());
  REQUIRE(sched
              .Register(std::make_unique<RecordingSystem>(
                  "R2", std::vector<ecs::ComponentId>{}, std::vector<ecs::ComponentId>{},
                  std::vector<ecs::ResourceId>{103}, std::vector<ecs::ResourceId>{}))
              .has_value());
  REQUIRE(sched.Build().has_value());
  REQUIRE(sched.Run(ecs::SystemDomain::Simulation, ecs::SystemPhase::Update, ctx).has_value());

  /* Both ran; no ordering constraint between pure readers (either order ok). */
  CHECK(IndexOf("R1") != U32_MAX);
  CHECK(IndexOf("R2") != U32_MAX);
}

TEST_CASE("Scheduler: component and resource deps chain in one graph") {
  REQUIRE(jobsystem::Initialize(2));
  ecs::World s;
  ecs::ResourceContext resources;
  resources.Set<ecs::World>(&s);
  ecs::SystemContext ctx = MakeSysContext(s, resources);
  ecs::SystemScheduler sched;
  g_log.clear();

  /* A writes component 301; B reads component 301 and writes resource 104;
     C reads resource 104. Expect A -> B -> C. */
  REQUIRE(sched
              .Register(std::make_unique<RecordingSystem>(
                  "A", std::vector<ecs::ComponentId>{}, std::vector<ecs::ComponentId>{301},
                  std::vector<ecs::ResourceId>{}, std::vector<ecs::ResourceId>{}))
              .has_value());
  REQUIRE(sched
              .Register(std::make_unique<RecordingSystem>(
                  "B", std::vector<ecs::ComponentId>{301}, std::vector<ecs::ComponentId>{},
                  std::vector<ecs::ResourceId>{}, std::vector<ecs::ResourceId>{104}))
              .has_value());
  REQUIRE(sched
              .Register(std::make_unique<RecordingSystem>(
                  "C", std::vector<ecs::ComponentId>{}, std::vector<ecs::ComponentId>{},
                  std::vector<ecs::ResourceId>{104}, std::vector<ecs::ResourceId>{}))
              .has_value());
  REQUIRE(sched.Build().has_value());
  REQUIRE(sched.Run(ecs::SystemDomain::Simulation, ecs::SystemPhase::Update, ctx).has_value());

  CHECK(IndexOf("A") != U32_MAX);
  CHECK(IndexOf("B") != U32_MAX);
  CHECK(IndexOf("C") != U32_MAX);
  CHECK(IndexOf("A") < IndexOf("B"));
  CHECK(IndexOf("B") < IndexOf("C"));
}

TEST_CASE("Scheduler: component and resource id spaces never cross-match") {
  REQUIRE(jobsystem::Initialize(2));
  ecs::World s;
  ecs::ResourceContext resources;
  resources.Set<ecs::World>(&s);
  ecs::SystemContext ctx = MakeSysContext(s, resources);
  ecs::SystemScheduler sched;
  g_log.clear();

  /* A writes COMPONENT id 101; B reads RESOURCE id 101 - same number, different
     spaces, so no edge (they may run in any order). */
  REQUIRE(sched
              .Register(std::make_unique<RecordingSystem>(
                  "A", std::vector<ecs::ComponentId>{}, std::vector<ecs::ComponentId>{101},
                  std::vector<ecs::ResourceId>{}, std::vector<ecs::ResourceId>{}))
              .has_value());
  REQUIRE(sched
              .Register(std::make_unique<RecordingSystem>(
                  "B", std::vector<ecs::ComponentId>{}, std::vector<ecs::ComponentId>{},
                  std::vector<ecs::ResourceId>{101}, std::vector<ecs::ResourceId>{}))
              .has_value());
  REQUIRE(sched.Build().has_value());
  REQUIRE(sched.Run(ecs::SystemDomain::Simulation, ecs::SystemPhase::Update, ctx).has_value());

  CHECK(IndexOf("A") != U32_MAX);
  CHECK(IndexOf("B") != U32_MAX);
}

TEST_CASE("Scheduler: domains isolate execution (Render vs Simulation)") {
  REQUIRE(jobsystem::Initialize(2));
  ecs::World s;
  ecs::ResourceContext resources;
  resources.Set<ecs::World>(&s);
  ecs::SystemContext ctx = MakeSysContext(s, resources);
  ecs::SystemScheduler sched;
  g_log.clear();

  REQUIRE(sched
              .Register(std::make_unique<RecordingSystem>(
                  "sim_sys", std::vector<ecs::ComponentId>{}, std::vector<ecs::ComponentId>{},
                  std::vector<ecs::ResourceId>{}, std::vector<ecs::ResourceId>{},
                  ecs::SystemDomain::Simulation))
              .has_value());
  REQUIRE(sched
              .Register(std::make_unique<RecordingSystem>(
                  "render_sys", std::vector<ecs::ComponentId>{}, std::vector<ecs::ComponentId>{},
                  std::vector<ecs::ResourceId>{}, std::vector<ecs::ResourceId>{},
                  ecs::SystemDomain::Render))
              .has_value());
  REQUIRE(sched.Build().has_value());

  REQUIRE(sched.Run(ecs::SystemDomain::Simulation, ecs::SystemPhase::Update, ctx).has_value());
  CHECK(IndexOf("sim_sys") != U32_MAX);
  CHECK(IndexOf("render_sys") == U32_MAX); /* Render-domain system not ticked */

  g_log.clear();
  REQUIRE(sched.Run(ecs::SystemDomain::Render, ecs::SystemPhase::Update, ctx).has_value());
  CHECK(IndexOf("render_sys") != U32_MAX);
  CHECK(IndexOf("sim_sys") == U32_MAX);
}

TEST_CASE("Scheduler: same-phase systems in different domains never conflict") {
  REQUIRE(jobsystem::Initialize(2));
  ecs::World s;
  ecs::ResourceContext resources;
  resources.Set<ecs::World>(&s);
  ecs::SystemContext ctx = MakeSysContext(s, resources);
  ecs::SystemScheduler sched;
  g_log.clear();

  /* Both write the same component id - but in different domains, so no edge. */
  REQUIRE(sched
              .Register(std::make_unique<RecordingSystem>(
                  "sim_writer", std::vector<ecs::ComponentId>{}, std::vector<ecs::ComponentId>{555},
                  std::vector<ecs::ResourceId>{}, std::vector<ecs::ResourceId>{},
                  ecs::SystemDomain::Simulation))
              .has_value());
  REQUIRE(sched
              .Register(std::make_unique<RecordingSystem>(
                  "render_writer", std::vector<ecs::ComponentId>{},
                  std::vector<ecs::ComponentId>{555}, std::vector<ecs::ResourceId>{},
                  std::vector<ecs::ResourceId>{}, ecs::SystemDomain::Render))
              .has_value());
  REQUIRE(sched.Build().has_value());

  REQUIRE(sched.Run(ecs::SystemDomain::Simulation, ecs::SystemPhase::Update, ctx).has_value());
  CHECK(IndexOf("sim_writer") != U32_MAX);
  CHECK(IndexOf("render_writer") == U32_MAX);
}
