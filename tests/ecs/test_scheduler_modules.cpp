#include <doctest.h>

#include <mosaic/core/jobsystem.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/registry_freeze.hpp>
#include <mosaic/ecs/system_scheduler.hpp>

#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace mosaic;
using ecs::SystemPhase;

/* Scheduler module ownership: phase separation (Update vs FixedUpdate),
 * UnregisterModule before a DLL unload, gameplay gating, and DAG ordering
 * within a phase. GPU-free. */

namespace {

std::mutex g_log_mtx;
std::vector<std::string> g_log;

struct RecordingSystem : ecs::System {
  std::string label;
  ecs::SystemPhase phase = ecs::SystemPhase::Update;
  std::vector<ecs::ComponentId> reads, writes;

  RecordingSystem(std::string l, ecs::SystemPhase ph = ecs::SystemPhase::Update,
                  std::vector<ecs::ComponentId> r = {}, std::vector<ecs::ComponentId> w = {})
      : label(std::move(l)), phase(ph), reads(std::move(r)), writes(std::move(w)) {}

  [[nodiscard]] ecs::SystemDescription Describe() const override {
    return {.name = label, .phase = phase, .reads = reads, .writes = writes};
  }
  void Execute(ecs::SystemContext &) override {
    std::scoped_lock lk(g_log_mtx);
    g_log.push_back(label);
  }
};

bool Ran(const char *label) {
  std::scoped_lock lk(g_log_mtx);
  for (const auto &s : g_log)
    if (s == label)
      return true;
  return false;
}

/* Builds the standard per-frame SystemContext the scheduler drives systems
 * with. */
ecs::SystemContext MakeSysContext(ecs::World &s, ecs::ResourceContext &resources) {
  static ecs::CommandBuffer commands;
  return ecs::SystemContext{&s, commands, resources, 0.016f, 0.008f, 0};
}

} /* namespace */

TEST_CASE("Scheduler: phases tick independently") {
  REQUIRE(jobsystem::Initialize(2));
  ecs::World s;
  ecs::ResourceContext resources;
  resources.Set<ecs::World>(&s);
  ecs::SystemContext ctx = MakeSysContext(s, resources);
  ecs::SystemScheduler sched;
  g_log.clear();

  REQUIRE(sched.Register(std::make_unique<RecordingSystem>("update_sys")).has_value());
  REQUIRE(sched.Register(std::make_unique<RecordingSystem>("fixed_sys", SystemPhase::PrePhysics))
              .has_value());
  REQUIRE(sched.Build().has_value());

  REQUIRE(sched.Run(ecs::SystemDomain::Simulation, SystemPhase::Update, ctx, ecs::ExecutionFilter{})
              .has_value());
  CHECK(Ran("update_sys"));
  CHECK_FALSE(Ran("fixed_sys"));

  g_log.clear();
  REQUIRE(sched.Run(ecs::SystemDomain::Simulation, SystemPhase::PrePhysics, ctx).has_value());
  CHECK(Ran("fixed_sys"));
  CHECK_FALSE(Ran("update_sys"));
}

TEST_CASE("Scheduler: UnregisterModule removes only that module's systems") {
  REQUIRE(jobsystem::Initialize(2));
  ecs::World s;
  ecs::ResourceContext resources;
  resources.Set<ecs::World>(&s);
  ecs::SystemContext ctx = MakeSysContext(s, resources);
  ecs::SystemScheduler sched;
  g_log.clear();

  REQUIRE(sched.Register(std::make_unique<RecordingSystem>("engine_sys"), /*owner=*/0).has_value());
  REQUIRE(sched.Register(std::make_unique<RecordingSystem>("game_sys_a"), /*owner=*/3).has_value());
  REQUIRE(sched
              .Register(std::make_unique<RecordingSystem>("game_fixed", SystemPhase::PrePhysics),
                        /*owner=*/3)
              .has_value());
  REQUIRE(sched.Build().has_value());

  REQUIRE(sched.Run(ecs::SystemDomain::Simulation, SystemPhase::Update, ctx, ecs::ExecutionFilter{})
              .has_value());
  REQUIRE(sched.Run(ecs::SystemDomain::Simulation, SystemPhase::PrePhysics, ctx).has_value());
  CHECK(Ran("engine_sys"));
  CHECK(Ran("game_sys_a"));
  CHECK(Ran("game_fixed"));

  sched.UnregisterModule(3);
  REQUIRE(sched.Build().has_value());
  g_log.clear();

  REQUIRE(sched.Run(ecs::SystemDomain::Simulation, SystemPhase::Update, ctx, ecs::ExecutionFilter{})
              .has_value());
  REQUIRE(sched.Run(ecs::SystemDomain::Simulation, SystemPhase::PrePhysics, ctx).has_value());
  CHECK(Ran("engine_sys"));
  CHECK_FALSE(Ran("game_sys_a"));
  CHECK_FALSE(Ran("game_fixed"));
}

TEST_CASE("Scheduler: module-systems policy gates module-owned systems only") {
  REQUIRE(jobsystem::Initialize(2));
  ecs::World s;
  ecs::ResourceContext resources;
  resources.Set<ecs::World>(&s);
  ecs::SystemContext ctx = MakeSysContext(s, resources);
  ecs::SystemScheduler sched;
  g_log.clear();

  REQUIRE(sched.Register(std::make_unique<RecordingSystem>("engine_sys"), 0).has_value());
  REQUIRE(sched.Register(std::make_unique<RecordingSystem>("game_sys"), 5).has_value());
  REQUIRE(sched.Build().has_value());

  /* The host (runtime/host) computes the active module set; the scheduler
     just applies it. Engine-only == {kEngineModuleId}; empty == everything. */
  ecs::ExecutionFilter module_off;
  module_off.active_modules.push_back(kEngineModuleId);
  REQUIRE(
      sched.Run(ecs::SystemDomain::Simulation, SystemPhase::Update, ctx, module_off).has_value());
  CHECK(Ran("engine_sys"));
  CHECK_FALSE(Ran("game_sys"));

  g_log.clear();
  const ecs::ExecutionFilter module_on; /* empty = all modules */
  REQUIRE(
      sched.Run(ecs::SystemDomain::Simulation, SystemPhase::Update, ctx, module_on).has_value());
  CHECK(Ran("game_sys"));
}

TEST_CASE("Scheduler: write->read dependency still orders within a phase") {
  REQUIRE(jobsystem::Initialize(2));
  ecs::World s;
  ecs::ResourceContext resources;
  resources.Set<ecs::World>(&s);
  ecs::SystemContext ctx = MakeSysContext(s, resources);
  ecs::SystemScheduler sched;
  g_log.clear();

  /* reader reads TransformComponent which writer writes -> writer first.
   * Register the reader FIRST so passing the test requires real ordering. */
  REQUIRE(sched
              .Register(std::make_unique<RecordingSystem>(
                  "reader", SystemPhase::PrePhysics,
                  std::vector<ecs::ComponentId>{ecs::ComponentIdFor<ecs::TransformComponent>()},
                  std::vector<ecs::ComponentId>{}))
              .has_value());
  REQUIRE(sched
              .Register(std::make_unique<RecordingSystem>(
                  "writer", SystemPhase::PrePhysics, std::vector<ecs::ComponentId>{},
                  std::vector<ecs::ComponentId>{ecs::ComponentIdFor<ecs::TransformComponent>()}))
              .has_value());
  REQUIRE(sched.Build().has_value());

  REQUIRE(sched.Run(ecs::SystemDomain::Simulation, SystemPhase::PrePhysics, ctx).has_value());
  REQUIRE(g_log.size() == 2);
  CHECK(g_log[0] == "writer");
  CHECK(g_log[1] == "reader");
}

TEST_CASE("Scheduler: new phases (PreUpdate/PostSimulate/PreRender) are isolated") {
  REQUIRE(jobsystem::Initialize(2));
  ecs::World s;
  ecs::ResourceContext resources;
  resources.Set<ecs::World>(&s);
  ecs::SystemContext ctx = MakeSysContext(s, resources);
  ecs::SystemScheduler sched;
  g_log.clear();

  REQUIRE(sched.Register(std::make_unique<RecordingSystem>("pre_update", SystemPhase::PreUpdate))
              .has_value());
  REQUIRE(sched.Register(std::make_unique<RecordingSystem>("post_sim", SystemPhase::PostPhysics))
              .has_value());
  REQUIRE(
      sched.Register(std::make_unique<RecordingSystem>("pre_render", SystemPhase::PrepareRender))
          .has_value());
  REQUIRE(sched.Register(std::make_unique<RecordingSystem>("update_sys")).has_value());
  REQUIRE(sched.Build().has_value());

  REQUIRE(sched.Run(ecs::SystemDomain::Simulation, SystemPhase::PreUpdate, ctx).has_value());
  CHECK(Ran("pre_update"));
  CHECK_FALSE(Ran("post_sim"));
  CHECK_FALSE(Ran("pre_render"));
  CHECK_FALSE(Ran("update_sys"));

  g_log.clear();
  REQUIRE(sched.Run(ecs::SystemDomain::Simulation, SystemPhase::PostPhysics, ctx).has_value());
  CHECK(Ran("post_sim"));
  CHECK_FALSE(Ran("pre_render"));

  g_log.clear();
  REQUIRE(sched.Run(ecs::SystemDomain::Simulation, SystemPhase::PrepareRender, ctx).has_value());
  CHECK(Ran("pre_render"));
  CHECK_FALSE(Ran("update_sys"));

  /* Run(Simulation, Update) executes the Update group set only. */
  g_log.clear();
  REQUIRE(sched.Run(ecs::SystemDomain::Simulation, SystemPhase::Update, ctx, ecs::ExecutionFilter{})
              .has_value());
  CHECK(Ran("update_sys"));
  CHECK_FALSE(Ran("pre_update"));
}

TEST_CASE("Registry freeze: one registration phase, quiescence re-opens") {
  /* Bare-scheduler tests never freeze, so the registries start open. */
  CHECK_FALSE(ecs::RegistriesFrozen());

  ecs::FreezeRegistries();
  CHECK(ecs::RegistriesFrozen());

  /* A quiescence window (module load/reload/unload) re-opens registration for
     its body and re-freezes on exit - including early returns. */
  {
    ecs::RegistryQuiescenceScope scope;
    CHECK_FALSE(ecs::RegistriesFrozen());
    /* Re-resolving an already-assigned id is not registration: no guard fires.
     */
    const u32 id = ecs::ComponentIdFor<ecs::TransformComponent>();
    CHECK(id != ecs::kInvalidComponentId);
  }
  CHECK(ecs::RegistriesFrozen());

  /* The scope is a no-op while the registries are already open. */
  ecs::UnfreezeRegistries();
  {
    ecs::RegistryQuiescenceScope scope;
    CHECK_FALSE(ecs::RegistriesFrozen());
  }
  CHECK_FALSE(ecs::RegistriesFrozen());
}

TEST_CASE("Scheduler: UnregisterModule drops new-phase systems too") {
  REQUIRE(jobsystem::Initialize(2));
  ecs::World s;
  ecs::ResourceContext resources;
  resources.Set<ecs::World>(&s);
  ecs::SystemContext ctx = MakeSysContext(s, resources);
  ecs::SystemScheduler sched;
  g_log.clear();

  REQUIRE(
      sched
          .Register(std::make_unique<RecordingSystem>("engine_prep", SystemPhase::PrepareRender), 0)
          .has_value());
  REQUIRE(
      sched.Register(std::make_unique<RecordingSystem>("game_prep", SystemPhase::PrepareRender), 7)
          .has_value());
  REQUIRE(sched.Build().has_value());

  REQUIRE(sched.Run(ecs::SystemDomain::Simulation, SystemPhase::PrepareRender, ctx).has_value());
  CHECK(Ran("engine_prep"));
  CHECK(Ran("game_prep"));

  sched.UnregisterModule(7);
  REQUIRE(sched.Build().has_value());
  g_log.clear();
  REQUIRE(sched.Run(ecs::SystemDomain::Simulation, SystemPhase::PrepareRender, ctx).has_value());
  CHECK(Ran("engine_prep"));
  CHECK_FALSE(Ran("game_prep"));
}

TEST_CASE("Scheduler: registration mistakes return errors instead of aborting") {
  struct UnknownDependency final : ecs::System {
    [[nodiscard]] ecs::SystemDescription Describe() const override {
      return {.name = "dependent", .after = {"missing_sys"}};
    }
    void Execute(ecs::SystemContext &) override { FAIL("must not run in a stage that failed"); }
  };

  ecs::World s;
  ecs::ResourceContext resources;
  ecs::SystemContext ctx = MakeSysContext(s, resources);
  ecs::SystemScheduler sched;
  g_log.clear();

  CHECK_FALSE(sched.Register(nullptr).has_value());
  CHECK_FALSE(sched.Register(std::make_unique<RecordingSystem>("")).has_value());
  REQUIRE(sched.Register(std::make_unique<RecordingSystem>("other_phase", SystemPhase::PrePhysics))
              .has_value());
  const VoidResult duplicate = sched.Register(std::make_unique<RecordingSystem>("other_phase"));
  REQUIRE_FALSE(duplicate.has_value());
  CHECK(duplicate.error().message.find("other_phase") != std::string::npos);

  REQUIRE(sched.Register(std::make_unique<UnknownDependency>()).has_value());
  const VoidResult built = sched.Build();
  REQUIRE_FALSE(built.has_value());
  CHECK(built.error().message.find("missing_sys") != std::string::npos);

  /* Only the stage with the bad reference is unusable. */
  CHECK_FALSE(sched.Run(ecs::SystemDomain::Simulation, SystemPhase::Update, ctx).has_value());
  CHECK(sched.Run(ecs::SystemDomain::Simulation, SystemPhase::PrePhysics, ctx).has_value());
  CHECK(Ran("other_phase"));
}

TEST_CASE("Scheduler: deterministic runs stay on the calling thread in a fixed order") {
  struct ThreadProbe final : ecs::System {
    std::string label;
    std::vector<std::thread::id> &threads;
    ThreadProbe(std::string l, std::vector<std::thread::id> &t) : label(std::move(l)), threads(t) {}
    [[nodiscard]] ecs::SystemDescription Describe() const override { return {.name = label}; }
    void Execute(ecs::SystemContext &) override {
      std::scoped_lock lk(g_log_mtx);
      g_log.push_back(label);
      threads.push_back(std::this_thread::get_id());
    }
  };

  REQUIRE(jobsystem::Initialize(2));
  ecs::World s;
  ecs::ResourceContext resources;
  ecs::SystemContext ctx = MakeSysContext(s, resources);
  ctx.deterministic = true;
  ecs::SystemScheduler sched;
  g_log.clear();

  std::vector<std::thread::id> threads;
  std::vector<std::string> expected;
  for (u32 i = 0u; i < 32u; ++i) {
    expected.push_back("probe_" + std::to_string(i));
    REQUIRE(sched.Register(std::make_unique<ThreadProbe>(expected.back(), threads)).has_value());
  }
  REQUIRE(sched.Build().has_value());
  REQUIRE(sched.Run(ecs::SystemDomain::Simulation, SystemPhase::Update, ctx).has_value());

  CHECK(g_log == expected);
  for (const std::thread::id id : threads)
    CHECK(id == std::this_thread::get_id());
}

TEST_CASE("Scheduler: Run sees systems registered or removed since the last Build") {
  ecs::World s;
  ecs::ResourceContext resources;
  ecs::SystemContext ctx = MakeSysContext(s, resources);
  ctx.deterministic = true;
  ecs::SystemScheduler sched;
  const auto run = [&] {
    g_log.clear();
    REQUIRE(sched.Run(ecs::SystemDomain::Simulation, SystemPhase::Update, ctx));
  };

  REQUIRE(sched.Register(std::make_unique<RecordingSystem>("engine_sys"), 0).has_value());
  REQUIRE(sched.Build().has_value());
  REQUIRE(sched.Register(std::make_unique<RecordingSystem>("game_sys"), 3).has_value());
  run();
  CHECK(Ran("game_sys"));

  sched.UnregisterModule(3);
  run();
  CHECK(Ran("engine_sys"));
  CHECK_FALSE(Ran("game_sys"));
}
