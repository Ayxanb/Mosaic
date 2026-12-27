#include <doctest.h>

#include <array>
#include <atomic>
#include <chrono>
#include <thread>
#include <filesystem>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

#include <mosaic/app/app.hpp>
#include <mosaic/app/schedule.hpp>
#include <mosaic/modules/abi_hash.hpp>
#include <mosaic/modules/module.hpp>
#include <fstream>
#include <memory>
#include <type_traits>

#include <mosaic/base/error.hpp>
#include <mosaic/core/crash_reporter.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/modules/hot_reload.hpp>
#include <mosaic/modules/semver.hpp>

namespace {

struct AlphaService {
  int value = 0;
};

struct BetaService {
  std::string label;
};

struct LifecycleLog {
  std::vector<std::string> events;
};

mosaic::VoidResult ActivateModA(mosaic::App &app) {
  auto *log = app.Query<LifecycleLog>();
  if (log == nullptr) {
    return std::unexpected(mosaic::Error{mosaic::ErrorCategory::InvalidArgument, "missing log"});
  }
  log->events.push_back("activate:mod.a");
  return {};
}

mosaic::VoidResult DeactivateModA(mosaic::App &app) {
  auto *log = app.Query<LifecycleLog>();
  if (log != nullptr) {
    log->events.push_back("deactivate:mod.a");
  }
  return {};
}

mosaic::VoidResult ActivateModB(mosaic::App &app) {
  auto *log = app.Query<LifecycleLog>();
  if (log == nullptr) {
    return std::unexpected(mosaic::Error{mosaic::ErrorCategory::InvalidArgument, "missing log"});
  }
  log->events.push_back("activate:mod.b");
  return {};
}

mosaic::VoidResult ActivateModBFail(mosaic::App &app) {
  auto *log = app.Query<LifecycleLog>();
  if (log != nullptr) {
    log->events.push_back("activate_fail:mod.b");
  }
  return std::unexpected(
      mosaic::Error{mosaic::ErrorCategory::DeviceFailure, "mod.b activation failed"});
}

mosaic::VoidResult DeactivateModB(mosaic::App &app) {
  auto *log = app.Query<LifecycleLog>();
  if (log != nullptr) {
    log->events.push_back("deactivate:mod.b");
  }
  return {};
}

mosaic::VoidResult ActivateModC(mosaic::App &app) {
  auto *log = app.Query<LifecycleLog>();
  if (log == nullptr) {
    return std::unexpected(mosaic::Error{mosaic::ErrorCategory::InvalidArgument, "missing log"});
  }
  log->events.push_back("activate:mod.c");
  return {};
}

mosaic::VoidResult ActivateModCFail(mosaic::App &app) {
  auto *log = app.Query<LifecycleLog>();
  if (log != nullptr) {
    log->events.push_back("activate_fail:mod.c");
  }
  return std::unexpected(
      mosaic::Error{mosaic::ErrorCategory::DeviceFailure, "mod.c activation failed"});
}

mosaic::VoidResult DeactivateModC(mosaic::App &app) {
  auto *log = app.Query<LifecycleLog>();
  if (log != nullptr) {
    log->events.push_back("deactivate:mod.c");
  }
  return {};
}

mosaic::ModuleDesc MakeDesc(std::string id, mosaic::SemVer version,
                            mosaic::SemVerRange host_api = {{1, 0, 0}, {2, 0, 0}},
                            mosaic::i32 load_order = 0) {
  mosaic::ModuleDesc desc;
  desc.id = std::move(id);
  desc.version = version;
  desc.host_api = host_api;
  desc.load_order = load_order;
  return desc;
}

} /* namespace */

TEST_CASE("mosaic::App multi-instance coexistence isolates roots, services, "
          "schedules, and CWD") {
  const std::filesystem::path cwd_before = std::filesystem::current_path();

  mosaic::AppConfig cfg_a;
  cfg_a.worker_threads = 1;
  cfg_a.app_root = "/virtual/mosaic/app_alpha";
  cfg_a.target_fps = 0.0;

  mosaic::AppConfig cfg_b;
  cfg_b.worker_threads = 2;
  cfg_b.app_root = "/virtual/mosaic/app_beta";
  cfg_b.target_fps = 60.0;

  auto res_a = mosaic::App::Create(cfg_a);
  auto res_b = mosaic::App::Create(cfg_b);
  REQUIRE(res_a.has_value());
  REQUIRE(res_b.has_value());

  mosaic::App &app_a = *res_a;
  mosaic::App &app_b = *res_b;

  CHECK(app_a.AppRoot() == cfg_a.app_root);
  CHECK(app_b.AppRoot() == cfg_b.app_root);
  CHECK(std::filesystem::current_path() == cwd_before);

  AlphaService alpha_a{101};
  AlphaService alpha_b{202};
  BetaService beta_b{"beta-only"};

  REQUIRE(app_a.Provide(&alpha_a).has_value());
  REQUIRE(app_b.Provide(&alpha_b).has_value());
  REQUIRE(app_b.Provide(&beta_b).has_value());

  /* Null and duplicate service registrations fail cleanly. */
  CHECK_FALSE(app_a.Provide<AlphaService>(nullptr).has_value());
  CHECK_FALSE(app_a.Provide(&alpha_b).has_value());

  REQUIRE(app_a.Query<AlphaService>() == &alpha_a);
  REQUIRE(app_b.Query<AlphaService>() == &alpha_b);
  CHECK(app_a.Query<BetaService>() == nullptr);
  REQUIRE(app_b.Query<BetaService>() == &beta_b);

  int ticks_a = 0;
  int ticks_b = 0;

  REQUIRE(app_a.MainSchedule().AddStage("sim_a").has_value());
  REQUIRE(app_a.MainSchedule()
              .AddSystem("sim_a", "bump_a",
                         [&](mosaic::App &a) -> mosaic::VoidResult {
                           auto *svc = a.Query<AlphaService>();
                           REQUIRE(svc != nullptr);
                           svc->value += 10;
                           ++ticks_a;
                           return {};
                         })
              .has_value());
  REQUIRE(app_a.MainSchedule().Compile().has_value());

  REQUIRE(app_b.MainSchedule().AddStage("sim_b").has_value());
  REQUIRE(app_b.MainSchedule()
              .AddSystem("sim_b", "bump_b",
                         [&](mosaic::App &b) -> mosaic::VoidResult {
                           auto *svc = b.Query<AlphaService>();
                           REQUIRE(svc != nullptr);
                           svc->value += 1;
                           ++ticks_b;
                           return {};
                         })
              .has_value());
  REQUIRE(app_b.MainSchedule().Compile().has_value());

  REQUIRE(app_a.StepFixed(1.0 / 60.0).has_value());
  CHECK(ticks_a == 1);
  CHECK(ticks_b == 0);
  CHECK(alpha_a.value == 111);
  CHECK(alpha_b.value == 202);

  REQUIRE(app_b.StepFixed(1.0 / 60.0).has_value());
  REQUIRE(app_b.StepFixed(1.0 / 60.0).has_value());
  CHECK(ticks_a == 1);
  CHECK(ticks_b == 2);
  CHECK(alpha_a.value == 111);
  CHECK(alpha_b.value == 204);

  app_a.Unprovide<AlphaService>();
  CHECK(app_a.Query<AlphaService>() == nullptr);
  CHECK(app_b.Query<AlphaService>() == &alpha_b);

  CHECK(app_a.Shutdown().has_value());
  CHECK(app_b.Shutdown().has_value());
  CHECK(std::filesystem::current_path() == cwd_before);
}

TEST_CASE("mosaic::AppConfig C08 target_fps validation and FrameBudgetNs") {
  const double invalid_fps[] = {
      std::numeric_limits<double>::quiet_NaN(),
      std::numeric_limits<double>::infinity(),
      -std::numeric_limits<double>::infinity(),
      -1.0,
      0.5,
      1e-12,
  };

  for (const double fps : invalid_fps) {
    mosaic::AppConfig cfg;
    cfg.target_fps = fps;
    auto res = mosaic::App::Create(cfg);
    CHECK_FALSE(res.has_value());
    if (!res.has_value()) {
      CHECK(res.error().category == mosaic::ErrorCategory::InvalidArgument);
    }
  }

  {
    mosaic::AppConfig cfg;
    cfg.target_fps = 0.0;
    auto res = mosaic::App::Create(cfg);
    REQUIRE(res.has_value());
    CHECK(res->FrameBudgetNs() == 0u);
    CHECK(res->Shutdown().has_value());
  }

  {
    mosaic::AppConfig cfg;
    cfg.target_fps = 60.0;
    auto res = mosaic::App::Create(cfg);
    REQUIRE(res.has_value());
    CHECK(res->FrameBudgetNs() == 16'666'667u);
    CHECK(res->Shutdown().has_value());
  }
}

TEST_CASE("mosaic::App::Shutdown C07 propagates first recorded error") {
  mosaic::AppConfig cfg;
  auto res = mosaic::App::Create(cfg);
  REQUIRE(res.has_value());
  mosaic::App &app = *res;

  app.RecordError(mosaic::Error{mosaic::ErrorCategory::IoFailure, "first fatal io error"});
  app.RecordError(mosaic::Error{mosaic::ErrorCategory::ParseFailure, "second later error"});

  const mosaic::VoidResult shutdown_res = app.Shutdown();
  REQUIRE_FALSE(shutdown_res.has_value());
  CHECK(shutdown_res.error().category == mosaic::ErrorCategory::IoFailure);
  CHECK(shutdown_res.error().message == "first fatal io error");
}

TEST_CASE("mosaic::Schedule topological ordering, RegisterRealtimeStages, and "
          "manual RunStage") {
  mosaic::AppConfig cfg;
  auto app_res = mosaic::App::Create(cfg);
  REQUIRE(app_res.has_value());
  mosaic::App &app = *app_res;

  SUBCASE("Explicit before/after constraints determine topological execution "
          "order") {
    mosaic::Schedule sched;
    std::vector<std::string> ran;

    const std::array<std::string_view, 1> before_mid{"mid"};
    const std::array<std::string_view, 1> after_mid{"mid"};

    REQUIRE(sched.AddStage("late", {}, after_mid).has_value());
    REQUIRE(sched.AddStage("mid").has_value());
    REQUIRE(sched.AddStage("early", before_mid, {}).has_value());

    REQUIRE(sched
                .AddSystem("early", "sys_early",
                           [&](mosaic::App &) -> mosaic::VoidResult {
                             ran.push_back("early");
                             return {};
                           })
                .has_value());
    REQUIRE(sched
                .AddSystem("mid", "sys_mid",
                           [&](mosaic::App &) -> mosaic::VoidResult {
                             ran.push_back("mid");
                             return {};
                           })
                .has_value());
    REQUIRE(sched
                .AddSystem("late", "sys_late",
                           [&](mosaic::App &) -> mosaic::VoidResult {
                             ran.push_back("late");
                             return {};
                           })
                .has_value());

    REQUIRE(sched.Compile().has_value());
    CHECK(sched.CompiledOrder() == std::vector<std::string>{"early", "mid", "late"});

    REQUIRE(sched.RunAll(app).has_value());
    CHECK(ran == std::vector<std::string>{"early", "mid", "late"});
  }

  SUBCASE("Compile groups stages by cadence and rejects a backwards dependency") {
    using mosaic::StageCadence;
    mosaic::Schedule sched;
    REQUIRE(sched.AddStage("draw", {}, {}, StageCadence::Render).has_value());
    REQUIRE(sched.AddStage("sim").has_value());
    REQUIRE(sched.AddStage("poll", {}, {}, StageCadence::FrameBegin).has_value());
    REQUIRE(sched.Compile().has_value());
    CHECK(sched.CompiledOrder() == std::vector<std::string>{"poll", "sim", "draw"});

    const std::array<std::string_view, 1> after_draw{"draw"};
    REQUIRE(sched.AddStage("late_sim", {}, after_draw).has_value());
    CHECK_FALSE(sched.Compile().has_value());
  }

  SUBCASE("RegisterRealtimeStages installs canonical stage chain") {
    mosaic::Schedule sched;
    REQUIRE(mosaic::RegisterRealtimeStages(sched).has_value());
    REQUIRE(sched.Compile().has_value());
    CHECK(sched.CompiledOrder() == std::vector<std::string>{"Input", "PreUpdate", "Physics",
                                                            "Update", "FrameUpdate", "Render",
                                                            "Present"});
  }
}

TEST_CASE("mosaic::Schedule rejects stage cycle by name and executes zero systems") {
  mosaic::AppConfig cfg;
  auto app_res = mosaic::App::Create(cfg);
  REQUIRE(app_res.has_value());
  mosaic::App &app = *app_res;

  mosaic::Schedule sched;
  int executed_systems = 0;

  const std::array<std::string_view, 1> after_c{"stage_c"};
  const std::array<std::string_view, 1> after_a{"stage_a"};
  const std::array<std::string_view, 1> after_b{"stage_b"};

  REQUIRE(sched.AddStage("stage_a", {}, after_c).has_value());
  REQUIRE(sched.AddStage("stage_b", {}, after_a).has_value());
  REQUIRE(sched.AddStage("stage_c", {}, after_b).has_value());

  for (const std::string_view st : {"stage_a", "stage_b", "stage_c"}) {
    REQUIRE(sched
                .AddSystem(st, "probe",
                           [&](mosaic::App &) -> mosaic::VoidResult {
                             ++executed_systems;
                             return {};
                           })
                .has_value());
  }

  const mosaic::VoidResult compile_res = sched.Compile();
  REQUIRE_FALSE(compile_res.has_value());
  CHECK(compile_res.error().message.find("stage_a") != std::string::npos);
  CHECK(compile_res.error().message.find("stage_b") != std::string::npos);
  CHECK(compile_res.error().message.find("stage_c") != std::string::npos);

  const mosaic::VoidResult run_res = sched.RunAll(app);
  CHECK_FALSE(run_res.has_value());
  CHECK(executed_systems == 0);
}

TEST_CASE("mosaic::SemVer parsing, formatting, and range containment") {
  const auto parsed = mosaic::ParseSemVer("1.2.3");
  REQUIRE(parsed.has_value());
  CHECK(*parsed == mosaic::SemVer{1, 2, 3});
  CHECK(mosaic::ToString(*parsed) == "1.2.3");

  CHECK_FALSE(mosaic::ParseSemVer("").has_value());
  CHECK_FALSE(mosaic::ParseSemVer("1.2").has_value());
  CHECK_FALSE(mosaic::ParseSemVer("01.2.3").has_value());
  CHECK_FALSE(mosaic::ParseSemVer("1.2.3.4").has_value());
  CHECK_FALSE(mosaic::ParseSemVer("1.a.3").has_value());

  const mosaic::SemVerRange range{{1, 0, 0}, {2, 0, 0}};
  CHECK_FALSE(range.Contains({0, 9, 9}));
  CHECK(range.Contains({1, 0, 0}));
  CHECK(range.Contains({1, 9, 9}));
  CHECK_FALSE(range.Contains({2, 0, 0}));
}

TEST_CASE("mosaic::ResolveModuleGraph topological order, load_order "
          "tie-breaker, and error cases") {
  const mosaic::SemVer host_api{1, 2, 0};

  SUBCASE("Happy path with topological ordering and load_order tie-breaker") {
    std::vector<mosaic::ModuleDesc> catalog;
    catalog.push_back(MakeDesc("core", {1, 0, 0}, {{1, 0, 0}, {2, 0, 0}}, 0));

    auto mod_late = MakeDesc("feature.late", {1, 0, 0}, {{1, 0, 0}, {2, 0, 0}}, 20);
    mod_late.deps.push_back({"core", {{1, 0, 0}, {2, 0, 0}}, false});
    catalog.push_back(std::move(mod_late));

    auto mod_early = MakeDesc("feature.early", {1, 0, 0}, {{1, 0, 0}, {2, 0, 0}}, 5);
    mod_early.deps.push_back({"core", {{1, 0, 0}, {2, 0, 0}}, false});
    catalog.push_back(std::move(mod_early));

    auto game = MakeDesc("game.root", {1, 0, 0}, {{1, 0, 0}, {2, 0, 0}}, 100);
    game.deps.push_back({"feature.late", {{1, 0, 0}, {2, 0, 0}}, false});
    game.deps.push_back({"feature.early", {{1, 0, 0}, {2, 0, 0}}, false});
    catalog.push_back(std::move(game));

    const std::array<std::string_view, 1> roots{"game.root"};
    const auto plan = mosaic::ResolveModuleGraph(catalog, roots, host_api);
    REQUIRE(plan.has_value());
    REQUIRE(plan->order.size() == 4);
    CHECK(plan->order[0]->id == "core");
    CHECK(plan->order[1]->id == "feature.early");
    CHECK(plan->order[2]->id == "feature.late");
    CHECK(plan->order[3]->id == "game.root");

    const auto shutdown_order = plan->ShutdownOrder();
    REQUIRE(shutdown_order.size() == 4);
    CHECK(shutdown_order[0]->id == "game.root");
    CHECK(shutdown_order[3]->id == "core");
  }

  SUBCASE("Missing root is rejected") {
    const std::vector<mosaic::ModuleDesc> catalog{MakeDesc("core", {1, 0, 0})};
    const std::array<std::string_view, 1> roots{"does.not.exist"};
    const auto plan = mosaic::ResolveModuleGraph(catalog, roots, host_api);
    CHECK_FALSE(plan.has_value());
  }

  SUBCASE("Missing required dependency is rejected") {
    auto app_mod = MakeDesc("game.app", {1, 0, 0});
    app_mod.deps.push_back({"missing.dep", {{1, 0, 0}, {2, 0, 0}}, false});
    const std::vector<mosaic::ModuleDesc> catalog{std::move(app_mod)};
    const std::array<std::string_view, 1> roots{"game.app"};
    const auto plan = mosaic::ResolveModuleGraph(catalog, roots, host_api);
    CHECK_FALSE(plan.has_value());
  }

  SUBCASE("Host API version mismatch is rejected") {
    const std::vector<mosaic::ModuleDesc> catalog{
        MakeDesc("future.mod", {1, 0, 0}, {{2, 0, 0}, {3, 0, 0}}),
    };
    const std::array<std::string_view, 1> roots{"future.mod"};
    const auto plan = mosaic::ResolveModuleGraph(catalog, roots, host_api);
    CHECK_FALSE(plan.has_value());
  }

  SUBCASE("Required dependency version mismatch is rejected") {
    std::vector<mosaic::ModuleDesc> catalog;
    catalog.push_back(MakeDesc("core", {2, 0, 0}));
    auto consumer = MakeDesc("consumer", {1, 0, 0});
    consumer.deps.push_back({"core", {{1, 0, 0}, {2, 0, 0}}, false});
    catalog.push_back(std::move(consumer));

    const std::array<std::string_view, 1> roots{"consumer"};
    const auto plan = mosaic::ResolveModuleGraph(catalog, roots, host_api);
    CHECK_FALSE(plan.has_value());
  }

  SUBCASE("Active optional dependency enforces version check; absent optional "
          "dep is allowed") {
    auto consumer = MakeDesc("consumer", {1, 0, 0});
    consumer.deps.push_back({"opt.mod", {{1, 0, 0}, {2, 0, 0}}, true});

    /* Absent optional dependency succeeds. */
    {
      const std::vector<mosaic::ModuleDesc> catalog{consumer};
      const std::array<std::string_view, 1> roots{"consumer"};
      const auto plan = mosaic::ResolveModuleGraph(catalog, roots, host_api);
      REQUIRE(plan.has_value());
      REQUIRE(plan->order.size() == 1);
      CHECK(plan->order[0]->id == "consumer");
    }

    /* Active optional dependency with incompatible version fails. */
    {
      const std::vector<mosaic::ModuleDesc> catalog{
          consumer,
          MakeDesc("opt.mod", {3, 0, 0}),
      };
      const std::array<std::string_view, 2> roots{"consumer", "opt.mod"};
      const auto plan = mosaic::ResolveModuleGraph(catalog, roots, host_api);
      CHECK_FALSE(plan.has_value());
    }

    /* Active optional dependency with compatible version succeeds and orders
     * before consumer. */
    {
      const std::vector<mosaic::ModuleDesc> catalog{
          consumer,
          MakeDesc("opt.mod", {1, 4, 0}),
      };
      const std::array<std::string_view, 2> roots{"consumer", "opt.mod"};
      const auto plan = mosaic::ResolveModuleGraph(catalog, roots, host_api);
      REQUIRE(plan.has_value());
      REQUIRE(plan->order.size() == 2);
      CHECK(plan->order[0]->id == "opt.mod");
      CHECK(plan->order[1]->id == "consumer");
    }
  }

  SUBCASE("Symmetric conflict rejection when only one module declares the "
          "conflict") {
    auto mod_a = MakeDesc("renderer.a", {1, 0, 0});
    mod_a.conflicts.push_back("renderer.b");
    auto mod_b = MakeDesc("renderer.b", {1, 0, 0});

    const std::vector<mosaic::ModuleDesc> catalog{mod_a, mod_b};
    const std::array<std::string_view, 2> roots_ab{"renderer.a", "renderer.b"};
    const std::array<std::string_view, 2> roots_ba{"renderer.b", "renderer.a"};

    CHECK_FALSE(mosaic::ResolveModuleGraph(catalog, roots_ab, host_api).has_value());
    CHECK_FALSE(mosaic::ResolveModuleGraph(catalog, roots_ba, host_api).has_value());
  }

  SUBCASE("Named cycle path rejection") {
    auto mod_a = MakeDesc("cyc.a", {1, 0, 0});
    mod_a.deps.push_back({"cyc.c", {{1, 0, 0}, {2, 0, 0}}, false});

    auto mod_b = MakeDesc("cyc.b", {1, 0, 0});
    mod_b.deps.push_back({"cyc.a", {{1, 0, 0}, {2, 0, 0}}, false});

    auto mod_c = MakeDesc("cyc.c", {1, 0, 0});
    mod_c.deps.push_back({"cyc.b", {{1, 0, 0}, {2, 0, 0}}, false});

    const std::vector<mosaic::ModuleDesc> catalog{std::move(mod_a), std::move(mod_b),
                                                  std::move(mod_c)};
    const std::array<std::string_view, 1> roots{"cyc.a"};
    const auto plan = mosaic::ResolveModuleGraph(catalog, roots, host_api);
    REQUIRE_FALSE(plan.has_value());
    CHECK(plan.error().message.find("cyc.a") != std::string::npos);
    CHECK(plan.error().message.find("cyc.b") != std::string::npos);
    CHECK(plan.error().message.find("cyc.c") != std::string::npos);
  }
}

TEST_CASE("mosaic::ModuleManager atomic rollback in strict reverse order on "
          "activation failure") {
  const mosaic::SemVer host_api{1, 0, 0};

  SUBCASE("Module #2 of 3 fails activation: module #1 rolls back and #3 never "
          "runs") {
    mosaic::AppConfig cfg;
    auto app_res = mosaic::App::Create(cfg);
    REQUIRE(app_res.has_value());
    mosaic::App &app = *app_res;

    LifecycleLog log;
    REQUIRE(app.Provide(&log).has_value());

    auto mod_a = MakeDesc("mod.a", {1, 0, 0});
    mod_a.activate = &ActivateModA;
    mod_a.deactivate = &DeactivateModA;

    auto mod_b = MakeDesc("mod.b", {1, 0, 0});
    mod_b.deps.push_back({"mod.a", {{1, 0, 0}, {2, 0, 0}}, false});
    mod_b.activate = &ActivateModBFail;
    mod_b.deactivate = &DeactivateModB;

    auto mod_c = MakeDesc("mod.c", {1, 0, 0});
    mod_c.deps.push_back({"mod.b", {{1, 0, 0}, {2, 0, 0}}, false});
    mod_c.activate = &ActivateModC;
    mod_c.deactivate = &DeactivateModC;

    const std::vector<mosaic::ModuleDesc> catalog{mod_a, mod_b, mod_c};
    const std::array<std::string_view, 1> roots{"mod.c"};
    const auto plan = mosaic::ResolveModuleGraph(catalog, roots, host_api);
    REQUIRE(plan.has_value());

    mosaic::ModuleManager mgr;
    const mosaic::VoidResult act_res = mgr.Activate(app, *plan);
    REQUIRE_FALSE(act_res.has_value());
    CHECK(act_res.error().message == "mod.b activation failed");
    CHECK(mgr.ActiveModules().empty());
    CHECK(log.events ==
          std::vector<std::string>{"activate:mod.a", "activate_fail:mod.b", "deactivate:mod.a"});
  }

  SUBCASE("Module #3 of 3 fails activation: #2 then #1 roll back in strict "
          "reverse order") {
    mosaic::AppConfig cfg;
    auto app_res = mosaic::App::Create(cfg);
    REQUIRE(app_res.has_value());
    mosaic::App &app = *app_res;

    LifecycleLog log;
    REQUIRE(app.Provide(&log).has_value());

    auto mod_a = MakeDesc("mod.a", {1, 0, 0});
    mod_a.activate = &ActivateModA;
    mod_a.deactivate = &DeactivateModA;

    auto mod_b = MakeDesc("mod.b", {1, 0, 0});
    mod_b.deps.push_back({"mod.a", {{1, 0, 0}, {2, 0, 0}}, false});
    mod_b.activate = &ActivateModB;
    mod_b.deactivate = &DeactivateModB;

    auto mod_c = MakeDesc("mod.c", {1, 0, 0});
    mod_c.deps.push_back({"mod.b", {{1, 0, 0}, {2, 0, 0}}, false});
    mod_c.activate = &ActivateModCFail;
    mod_c.deactivate = &DeactivateModC;

    const std::vector<mosaic::ModuleDesc> catalog{mod_a, mod_b, mod_c};
    const std::array<std::string_view, 1> roots{"mod.c"};
    const auto plan = mosaic::ResolveModuleGraph(catalog, roots, host_api);
    REQUIRE(plan.has_value());

    mosaic::ModuleManager mgr;
    const mosaic::VoidResult act_res = mgr.Activate(app, *plan);
    REQUIRE_FALSE(act_res.has_value());
    CHECK(act_res.error().message == "mod.c activation failed");
    CHECK(mgr.ActiveModules().empty());
    CHECK(log.events == std::vector<std::string>{
                            "activate:mod.a",
                            "activate:mod.b",
                            "activate_fail:mod.c",
                            "deactivate:mod.b",
                            "deactivate:mod.a",
                        });
  }
}

TEST_CASE("mosaic::kToolchainAbiHash and VerifyToolchainAbi match and mismatch") {
  CHECK(mosaic::kToolchainAbiHash != 0u);
  CHECK(mosaic::VerifyToolchainAbi(mosaic::kToolchainAbiHash).has_value());

  const mosaic::VoidResult mismatch =
      mosaic::VerifyToolchainAbi(mosaic::kToolchainAbiHash ^ 0x1ull);
  REQUIRE_FALSE(mismatch.has_value());
  CHECK(mismatch.error().category == mosaic::ErrorCategory::InvalidArgument);
  CHECK(mismatch.error().message.find("mismatch") != std::string::npos);
}

TEST_CASE("mosaic::App owned resources destroy in strict reverse registration "
          "order and Query is const-correct") {
  struct DestructionTracker {
    std::vector<std::string> *log = nullptr;
    std::string name;
    ~DestructionTracker() {
      if (log != nullptr) {
        log->push_back(name);
      }
    }
  };
  struct FirstOwned : DestructionTracker {
    FirstOwned(std::vector<std::string> *l, std::string n) : DestructionTracker{l, std::move(n)} {}
  };
  struct SecondOwned : DestructionTracker {
    SecondOwned(std::vector<std::string> *l, std::string n) : DestructionTracker{l, std::move(n)} {}
  };
  struct ThirdOwned : DestructionTracker {
    ThirdOwned(std::vector<std::string> *l, std::string n) : DestructionTracker{l, std::move(n)} {}
  };

  SUBCASE("Shutdown destroys owned resources in strict LIFO order") {
    std::vector<std::string> destroyed;
    mosaic::AppConfig cfg;
    auto app_res = mosaic::App::Create(cfg);
    REQUIRE(app_res.has_value());
    mosaic::App &app = *app_res;

    auto r1 = app.EmplaceResource<FirstOwned>(&destroyed, "first");
    auto r2 = app.EmplaceResource<SecondOwned>(&destroyed, "second");
    auto r3 = app.EmplaceResource<ThirdOwned>(&destroyed, "third");
    REQUIRE(r1.has_value());
    REQUIRE(r2.has_value());
    REQUIRE(r3.has_value());

    /* Duplicate registration (either EmplaceResource or Provide) is rejected. */
    CHECK_FALSE(app.EmplaceResource<FirstOwned>(&destroyed, "dup").has_value());
    CHECK_FALSE(app.Provide(*r1).has_value());

    /* Const-correct Query() overloads. */
    const mosaic::App &const_app = app;
    static_assert(std::is_same_v<decltype(app.Query<FirstOwned>()), FirstOwned *>);
    static_assert(std::is_same_v<decltype(const_app.Query<FirstOwned>()), const FirstOwned *>);
    CHECK(app.Query<FirstOwned>() == *r1);
    CHECK(const_app.Query<FirstOwned>() == *r1);

    /* Explicit RemoveResource destroys only the target owned resource. */
    CHECK(app.RemoveResource<SecondOwned>());
    CHECK_FALSE(app.RemoveResource<SecondOwned>());
    CHECK(app.Query<SecondOwned>() == nullptr);
    CHECK(destroyed == std::vector<std::string>{"second"});

    /* Remaining resources destroy in strict reverse registration order. */
    REQUIRE(app.Shutdown().has_value());
    CHECK(destroyed == std::vector<std::string>{"second", "third", "first"});
    CHECK(app.Query<FirstOwned>() == nullptr);
    CHECK(app.Query<ThirdOwned>() == nullptr);
  }

  SUBCASE("Destructor destroys owned resources in strict LIFO order without "
          "explicit Shutdown") {
    std::vector<std::string> destroyed;
    {
      mosaic::AppConfig cfg;
      auto app_res = mosaic::App::Create(cfg);
      REQUIRE(app_res.has_value());
      REQUIRE(app_res->EmplaceResource<FirstOwned>(&destroyed, "first").has_value());
      REQUIRE(app_res->EmplaceResource<SecondOwned>(&destroyed, "second").has_value());
    }
    CHECK(destroyed == std::vector<std::string>{"second", "first"});
  }
}

TEST_CASE("mosaic::Error::WithContext and MOSAIC_TRY / MOSAIC_TRY_ASSIGN") {
  /* Rvalue and const-lvalue WithContext chaining. */
  const mosaic::Error base{mosaic::ErrorCategory::IoFailure, "file missing"};
  const mosaic::Error from_lvalue = base.WithContext("load_texture");
  CHECK(from_lvalue.category == mosaic::ErrorCategory::IoFailure);
  CHECK(from_lvalue.message == "load_texture: file missing");
  CHECK(base.message == "file missing");
  CHECK(base.location.line() > 0u);

  const mosaic::Error from_rvalue = mosaic::Error{mosaic::ErrorCategory::ParseFailure, "bad header"}
                                        .WithContext("gltf")
                                        .WithContext("scene_import");
  CHECK(from_rvalue.category == mosaic::ErrorCategory::ParseFailure);
  CHECK(from_rvalue.message == "scene_import: gltf: bad header");

  auto step_ok = []() -> mosaic::VoidResult { return {}; };
  auto step_fail = []() -> mosaic::VoidResult {
    return std::unexpected(mosaic::Error{mosaic::ErrorCategory::InvalidArgument, "boom"});
  };
  auto make_unique_val = [](bool ok) -> mosaic::Result<std::unique_ptr<int>> {
    if (!ok) {
      return std::unexpected(mosaic::Error{mosaic::ErrorCategory::DeviceFailure, "no device"});
    }
    return std::make_unique<int>(42);
  };

  auto run_pipeline = [&](bool fail_void, bool fail_val) -> mosaic::Result<int> {
    MOSAIC_TRY(step_ok());
    if (fail_void) {
      MOSAIC_TRY(step_fail());
    }
    MOSAIC_TRY_ASSIGN(auto ptr, make_unique_val(!fail_val));
    return *ptr;
  };

  const auto ok_res = run_pipeline(false, false);
  REQUIRE(ok_res.has_value());
  CHECK(*ok_res == 42);

  const auto fail_void_res = run_pipeline(true, false);
  REQUIRE_FALSE(fail_void_res.has_value());
  CHECK(fail_void_res.error().category == mosaic::ErrorCategory::InvalidArgument);
  CHECK(fail_void_res.error().message == "boom");

  const auto fail_val_res = run_pipeline(false, true);
  REQUIRE_FALSE(fail_val_res.has_value());
  CHECK(fail_val_res.error().category == mosaic::ErrorCategory::DeviceFailure);
  CHECK(fail_val_res.error().message == "no device");
}

TEST_CASE("mosaic::ecs::World::Spawn fluent EntityBuilder and ComponentType "
          "concept") {
  struct Position {
    float x = 0.0f;
    float y = 0.0f;
  };
  struct Health {
    int hp = 100;
  };
  struct NonMovable {
    NonMovable() = default;
    NonMovable(const NonMovable &) = delete;
    NonMovable(NonMovable &&) = delete;
  };

  static_assert(mosaic::ecs::ComponentType<Position>);
  static_assert(mosaic::ecs::ComponentType<Health>);
  static_assert(!mosaic::ecs::ComponentType<Position &>);
  static_assert(!mosaic::ecs::ComponentType<const Position>);
  static_assert(!mosaic::ecs::ComponentType<volatile Position>);
  static_assert(!mosaic::ecs::ComponentType<NonMovable>);

  mosaic::ecs::World world;
  const mosaic::ecs::Entity e1 = world.Spawn().With(Position{1.5f, 2.5f}).With(Health{75}).Id();
  REQUIRE(world.IsValid(e1));
  REQUIRE(world.Has<Position>(e1));
  REQUIRE(world.Has<Health>(e1));
  CHECK(world.Get<Position>(e1).x == doctest::Approx(1.5f));
  CHECK(world.Get<Position>(e1).y == doctest::Approx(2.5f));
  CHECK(world.Get<Health>(e1).hp == 75);

  /* Implicit conversion via operator Entity() const noexcept. */
  const mosaic::ecs::Entity e2 = world.Spawn().With(Position{9.0f, -3.0f});
  REQUIRE(world.IsValid(e2));
  REQUIRE(world.Has<Position>(e2));
  CHECK_FALSE(world.Has<Health>(e2));
  CHECK(world.Get<Position>(e2).x == doctest::Approx(9.0f));
}

TEST_CASE("mosaic::ShadowCopyModuleLoader sweeps orphaned .hot.* files on init") {
  const std::filesystem::path tmp_dir =
      std::filesystem::temp_directory_path() / "mosaic_hot_reload_sweep_test";
  std::error_code ec;
  std::filesystem::remove_all(tmp_dir, ec);
  std::filesystem::create_directories(tmp_dir, ec);
  REQUIRE(!ec);

  const std::filesystem::path orphan1 = tmp_dir / "gameplay.hot.1.so";
  const std::filesystem::path orphan2 = tmp_dir / "gameplay.hot.2.dll";
  const std::filesystem::path keeper = tmp_dir / "gameplay.so";
  {
    std::ofstream(orphan1) << "stale1";
    std::ofstream(orphan2) << "stale2";
    std::ofstream(keeper) << "active";
  }

  mosaic::ShadowCopyModuleLoader loader(tmp_dir.string());
  CHECK_FALSE(std::filesystem::exists(orphan1));
  CHECK_FALSE(std::filesystem::exists(orphan2));
  CHECK(std::filesystem::exists(keeper));

  std::filesystem::remove_all(tmp_dir, ec);
}

TEST_CASE("mosaic::App StepFixed and RunStages run parallel-safe systems "
          "with conflict rules and stage barriers") {
  struct SharedResourceA {};
  struct SharedResourceB {};

  mosaic::AppConfig cfg;
  cfg.worker_threads = 2u;
  cfg.install_crash_handler = false;
  auto app_res = mosaic::App::Create(cfg);
  REQUIRE(app_res.has_value());
  mosaic::App &app = *app_res;

  auto &sched = app.MainSchedule();
  REQUIRE(sched.AddStage("Stage1").has_value());
  const std::array<std::string_view, 1> after_s1{"Stage1"};
  REQUIRE(sched.AddStage("Stage2", {}, after_s1).has_value());
  const std::array<std::string_view, 1> after_s2{"Stage2"};
  REQUIRE(sched.AddStage("Render", {}, after_s2, mosaic::StageCadence::Render).has_value());

  std::atomic<int> in_flight_readers{0};
  std::atomic<int> max_concurrent_readers{0};
  std::atomic<int> stage1_done{0};
  std::atomic<int> stage2_saw_stage1_done{0};
  std::atomic<int> render_runs{0};
  std::atomic<int> writer_value{0};
  std::atomic<int> reader_after_writer_value{0};

  auto record_reader = [&](mosaic::App &) -> mosaic::VoidResult {
    const int active = in_flight_readers.fetch_add(1, std::memory_order_acq_rel) + 1;
    int prev_max = max_concurrent_readers.load(std::memory_order_relaxed);
    while (active > prev_max && !max_concurrent_readers.compare_exchange_weak(
                                    prev_max, active, std::memory_order_relaxed)) {
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    in_flight_readers.fetch_sub(1, std::memory_order_acq_rel);
    stage1_done.fetch_add(1, std::memory_order_release);
    return {};
  };

  /* Two shared readers on SharedResourceA may execute concurrently. */
  mosaic::SystemAccess read_a;
  read_a.parallel_safe = true;
  read_a.reads = {mosaic::TypeIdOf<SharedResourceA>()};

  REQUIRE(sched.AddSystem("Stage1", "Reader1", record_reader, read_a).has_value());
  REQUIRE(sched.AddSystem("Stage1", "Reader2", record_reader, read_a).has_value());

  /* Writer on SharedResourceB followed by Reader on SharedResourceB must
   * serialize due to write->read hazard. */
  mosaic::SystemAccess write_b;
  write_b.parallel_safe = true;
  write_b.writes = {mosaic::TypeIdOf<SharedResourceB>()};

  mosaic::SystemAccess read_b;
  read_b.parallel_safe = true;
  read_b.reads = {mosaic::TypeIdOf<SharedResourceB>()};

  REQUIRE(sched
              .AddSystem(
                  "Stage1", "WriterB",
                  [&](mosaic::App &) -> mosaic::VoidResult {
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                    writer_value.store(77, std::memory_order_release);
                    stage1_done.fetch_add(1, std::memory_order_release);
                    return {};
                  },
                  write_b)
              .has_value());
  REQUIRE(sched
              .AddSystem(
                  "Stage1", "ReaderAfterWriterB",
                  [&](mosaic::App &) -> mosaic::VoidResult {
                    reader_after_writer_value.store(writer_value.load(std::memory_order_acquire),
                                                    std::memory_order_release);
                    stage1_done.fetch_add(1, std::memory_order_release);
                    return {};
                  },
                  read_b)
              .has_value());

  /* Stage2 must only execute after all 4 Stage1 systems finish. */
  REQUIRE(sched
              .AddSystem(
                  "Stage2", "BarrierCheck",
                  [&](mosaic::App &) -> mosaic::VoidResult {
                    stage2_saw_stage1_done.store(stage1_done.load(std::memory_order_acquire),
                                                 std::memory_order_release);
                    return {};
                  },
                  true)
              .has_value());

  REQUIRE(sched
              .AddSystem(
                  "Render", "RenderSys",
                  [&](mosaic::App &) -> mosaic::VoidResult {
                    render_runs.fetch_add(1, std::memory_order_relaxed);
                    return {};
                  },
                  false)
              .has_value());

  REQUIRE(sched.Compile().has_value());

  /* The Fixed cadence skips Render while running Stage1 and Stage2 in parallel
   * with conflict ordering. */
  REQUIRE(app.RunStages(mosaic::StageCadence::Fixed, 1.0 / 60.0).has_value());
  CHECK(stage1_done.load() == 4);
  CHECK(stage2_saw_stage1_done.load() == 4);
  CHECK(reader_after_writer_value.load() == 77);
  CHECK(render_runs.load() == 0);
  CHECK(max_concurrent_readers.load() >= 1);

  /* StepFixed executes all stages including Render. */
  stage1_done.store(0);
  writer_value.store(0);
  reader_after_writer_value.store(0);
  REQUIRE(app.StepFixed(1.0 / 60.0).has_value());
  CHECK(stage1_done.load() == 4);
  CHECK(stage2_saw_stage1_done.load() == 4);
  CHECK(reader_after_writer_value.load() == 77);
  CHECK(render_runs.load() == 1);

  CHECK(app.Shutdown().has_value());
}

TEST_CASE("mosaic::App honors AppConfig::allocator and owns default "
          "TaggedHeapAllocator") {
  struct SampleOwnedResource {
    u64 payload[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  };

  SUBCASE("Default allocator is an App-owned TaggedHeapAllocator with live stats") {
    mosaic::AppConfig cfg;
    cfg.allocator = nullptr;
    cfg.install_crash_handler = false;
    auto app_res = mosaic::App::Create(cfg);
    REQUIRE(app_res.has_value());
    mosaic::App &app = *app_res;

    mosaic::Allocator *alloc = app.GetAllocator();
    REQUIRE(alloc != nullptr);
    const mosaic::AllocStats initial_stats = alloc->Stats();
    CHECK(initial_stats.total_allocs >= 1u);
    CHECK(initial_stats.live_bytes > 0u);

    auto emplaced = app.EmplaceResource<SampleOwnedResource>();
    REQUIRE(emplaced.has_value());
    const mosaic::AllocStats after_emplace = alloc->Stats();
    CHECK(after_emplace.live_bytes >= initial_stats.live_bytes + sizeof(SampleOwnedResource));
    CHECK(after_emplace.peak_bytes >= after_emplace.live_bytes);

    CHECK(app.Shutdown().has_value());
    const mosaic::AllocStats after_shutdown = alloc->Stats();
    CHECK(after_shutdown.live_bytes == 0u);
    CHECK(after_shutdown.total_frees == after_shutdown.total_allocs);
  }

  SUBCASE("Explicit AppConfig::allocator is stored and used without double-free") {
    mosaic::TaggedHeapAllocator custom_alloc;
    mosaic::AppConfig cfg;
    cfg.allocator = &custom_alloc;
    cfg.install_crash_handler = false;

    {
      auto app_res = mosaic::App::Create(cfg);
      REQUIRE(app_res.has_value());
      mosaic::App &app = *app_res;

      CHECK(app.GetAllocator() == &custom_alloc);
      CHECK(custom_alloc.LiveBytesForTag(mosaic::AllocTag::App) > 0u);

      auto emplaced = app.EmplaceResource<SampleOwnedResource>();
      REQUIRE(emplaced.has_value());
      CHECK(custom_alloc.LiveBytesForTag(mosaic::AllocTag::App) >= sizeof(SampleOwnedResource));

      CHECK(app.Shutdown().has_value());
    }

    CHECK(custom_alloc.HasZeroLeaks());
    CHECK(custom_alloc.LiveBytesForTag(mosaic::AllocTag::App) == 0u);
  }
}

TEST_CASE("mosaic::App standalone StepFixed resets WorkerFrameArena per frame") {
  mosaic::AppConfig cfg;
  cfg.worker_threads = 2u;
  cfg.install_crash_handler = false;
  auto app_res = mosaic::App::Create(cfg);
  REQUIRE(app_res.has_value());
  mosaic::App &app = *app_res;

  std::atomic<u32> failures{0u};
  std::atomic<u32> worker_hits{0u};

  auto &sched = app.MainSchedule();
  REQUIRE(sched.AddStage("Sim").has_value());
  auto scratch_fn = [&](mosaic::App &) -> mosaic::VoidResult {
    if (mosaic::WorkerFrameArena *wa = mosaic::WorkerFrameArena::Get(); wa != nullptr) {
      /* 64 KiB per frame across 12 frames exceeds the 256 KiB per-worker arena
       * unless StepFixed resets WorkerFrameArena every frame. */
      void *p = wa->Alloc(64u * 1024u, 64u);
      if (p == nullptr) {
        failures.fetch_add(1u, std::memory_order_relaxed);
      } else {
        worker_hits.fetch_add(1u, std::memory_order_relaxed);
      }
    }
    return {};
  };
  REQUIRE(sched.AddSystem("Sim", "ScratchA", scratch_fn, true).has_value());
  REQUIRE(sched.AddSystem("Sim", "ScratchB", scratch_fn, true).has_value());
  REQUIRE(sched.Compile().has_value());

  for (u64 frame = 0u; frame < 12u; ++frame) {
    REQUIRE(app.StepFixed(1.0 / 60.0).has_value());
    CHECK(app.FrameIndex() == frame + 1u);
  }

  CHECK(failures.load() == 0u);
  CHECK(app.Shutdown().has_value());
}

TEST_CASE("ResolveModuleGraph rejects mismatched ModuleDesc::abi_hash") {
  mosaic::ModuleDesc mod;
  mod.id = "test.abi_mismatch";
  mod.version = {1, 0, 0};
  mod.host_api = {{1, 0, 0}, {2, 0, 0}};
  mod.abi_hash = mosaic::kToolchainAbiHash ^ 0x1ULL;

  const std::array<mosaic::ModuleDesc, 1> bad_catalog{mod};
  const std::array<std::string_view, 1> roots{"test.abi_mismatch"};
  const auto bad_plan = mosaic::ResolveModuleGraph(bad_catalog, roots, {1, 0, 0});
  CHECK_FALSE(bad_plan.has_value());

  mod.abi_hash = mosaic::kToolchainAbiHash;
  const std::array<mosaic::ModuleDesc, 1> good_catalog{mod};
  const auto good_plan = mosaic::ResolveModuleGraph(good_catalog, roots, {1, 0, 0});
  CHECK(good_plan.has_value());
}

TEST_CASE("mosaic::App Shutdown is idempotent and moved-from App is safe") {
  mosaic::AppConfig cfg;
  cfg.worker_threads = 0u;
  cfg.serial_mode = true;
  cfg.install_crash_handler = false;

  auto app_res = mosaic::App::Create(cfg);
  REQUIRE(app_res.has_value());
  mosaic::App app1 = std::move(*app_res);
  mosaic::App app2 = std::move(app1);

  /* Moved-from App must tolerate Shutdown() and destruction safely. */
  CHECK(app1.Shutdown().has_value());

  /* Active App Shutdown() must be idempotent across repeated calls. */
  CHECK(app2.Shutdown().has_value());
  CHECK(app2.Shutdown().has_value());
}

TEST_CASE("mosaic::App destructor and move-assignment decommit WorkerFrameArena pages") {
  mosaic::AppConfig cfg;
  cfg.worker_threads = 2u;
  cfg.install_crash_handler = false;

  /* Destructor without explicit Shutdown() must decommit worker arenas. */
  {
    auto app_res = mosaic::App::Create(cfg);
    REQUIRE(app_res.has_value());
    app_res->BeginFrame(0u);
    mosaic::WorkerFrameArena *wa = mosaic::WorkerFrameArena::Get();
    REQUIRE(wa != nullptr);
    REQUIRE(wa->Alloc(32u * 1024u, 64u) != nullptr);
    CHECK(mosaic::WorkerFrameArenaCommittedBytes() > 0u);
  }
  CHECK(mosaic::WorkerFrameArenaCommittedBytes() == 0u);

  /* Move-assignment over a live App must shut it down and decommit worker arenas. */
  auto dst_res = mosaic::App::Create(cfg);
  auto src_res = mosaic::App::Create(cfg);
  REQUIRE(dst_res.has_value());
  REQUIRE(src_res.has_value());

  dst_res->BeginFrame(0u);
  mosaic::WorkerFrameArena *wa = mosaic::WorkerFrameArena::Get();
  REQUIRE(wa != nullptr);
  REQUIRE(wa->Alloc(32u * 1024u, 64u) != nullptr);
  CHECK(mosaic::WorkerFrameArenaCommittedBytes() > 0u);

  *dst_res = std::move(*src_res);
  CHECK(mosaic::WorkerFrameArenaCommittedBytes() == 0u);
  CHECK(dst_res->Shutdown().has_value());
}

TEST_CASE("mosaic::App move semantics transfer recorded errors, teardown order, and worker count") {
  /* Attaching to the already-initialized job system records the actual worker count. */
  const u32 active_workers = mosaic::jobsystem::GetWorkerCount();
  REQUIRE(active_workers > 0u);

  mosaic::AppConfig cfg_a;
  cfg_a.worker_threads = (active_workers == 1u) ? 4u : 1u;
  cfg_a.install_crash_handler = false;

  auto dst_res = mosaic::App::Create(cfg_a);
  REQUIRE(dst_res.has_value());
  CHECK(dst_res->WorkerThreads() == active_workers);

  /* Populate destination App with owned resource, schedule, and frame arena usage. */
  bool dst_resource_destroyed = false;
  struct GuardResource {
    bool *flag = nullptr;
    ~GuardResource() {
      if (flag != nullptr) {
        *flag = true;
      }
    }
  };
  REQUIRE(dst_res->EmplaceResource<GuardResource>(&dst_resource_destroyed).has_value());
  REQUIRE(dst_res->MainSchedule().AddStage("Sim").has_value());
  REQUIRE(dst_res->MainSchedule()
              .AddSystem("Sim", "Noop", [](mosaic::App &) -> mosaic::VoidResult { return {}; })
              .has_value());
  REQUIRE(dst_res->StepFixed(1.0 / 60.0).has_value());
  REQUIRE(dst_res->FrameArena().Alloc(128u, 16u) != nullptr);

  /* Source App records an error and is move-constructed then move-assigned into dst. */
  mosaic::AppConfig cfg_b;
  cfg_b.worker_threads = 0u;
  cfg_b.serial_mode = true;
  cfg_b.install_crash_handler = false;
  auto src_res = mosaic::App::Create(cfg_b);
  REQUIRE(src_res.has_value());
  src_res->RecordError(
      mosaic::Error{mosaic::ErrorCategory::DeviceFailure, "propagated move error"});

  mosaic::App moved_ctor = std::move(*src_res);
  CHECK(src_res->Shutdown().has_value());

  *dst_res = std::move(moved_ctor);
  CHECK(dst_resource_destroyed);
  CHECK(moved_ctor.Shutdown().has_value());

  const mosaic::VoidResult shutdown_res = dst_res->Shutdown();
  REQUIRE_FALSE(shutdown_res.has_value());
  CHECK(shutdown_res.error().category == mosaic::ErrorCategory::DeviceFailure);
  CHECK(shutdown_res.error().message == "propagated move error");
}

TEST_CASE("App::Shutdown uninstalls crash handler when App installed it") {
  mosaic::crash::Uninstall();
  REQUIRE_FALSE(mosaic::crash::IsInstalled());

  mosaic::AppConfig cfg{};
  cfg.install_crash_handler = true;
  cfg.worker_threads = 0u;
  auto app_res = mosaic::App::Create(cfg);
  REQUIRE(app_res.has_value());
  CHECK(mosaic::crash::IsInstalled());

  CHECK(app_res->Shutdown().has_value());
  CHECK_FALSE(mosaic::crash::IsInstalled());
}

TEST_CASE("ModuleManager::ActivateModules resolves, activates, and rolls back atomically") {
  mosaic::AppConfig cfg{};
  cfg.install_crash_handler = false;
  cfg.worker_threads = 0u;
  auto app_res = mosaic::App::Create(cfg);
  REQUIRE(app_res.has_value());

  static int s_deactivated = 0;
  s_deactivated = 0;

  mosaic::ModuleDesc m_ok{};
  m_ok.id = "mosaic.test.ok";
  m_ok.version = {1, 0, 0};
  m_ok.host_api = mosaic::HostApiRange();
  m_ok.activate = [](mosaic::App &) -> mosaic::VoidResult { return {}; };
  m_ok.deactivate = [](mosaic::App &) -> mosaic::VoidResult {
    ++s_deactivated;
    return {};
  };

  mosaic::ModuleDesc m_fail{};
  m_fail.id = "mosaic.test.fail";
  m_fail.version = {1, 0, 0};
  m_fail.host_api = mosaic::HostApiRange();
  m_fail.deps = {mosaic::ModuleDep{.id = "mosaic.test.ok", .version = {{1, 0, 0}, {2, 0, 0}}}};
  m_fail.activate = [](mosaic::App &) -> mosaic::VoidResult {
    return std::unexpected(
        mosaic::Error{mosaic::ErrorCategory::DeviceFailure, "intentional test failure"});
  };

  mosaic::ModuleManager mgr;
  const std::array<mosaic::ModuleDesc, 1> single = {m_ok};
  REQUIRE(mgr.ActivateModules(*app_res, single).has_value());
  CHECK(mgr.ActiveModules().size() == 1u);
  REQUIRE(mgr.DeactivateAll(*app_res).has_value());
  CHECK(s_deactivated == 1);

  s_deactivated = 0;
  const std::array<mosaic::ModuleDesc, 2> pair = {m_ok, m_fail};
  auto fail_res = mgr.ActivateModules(*app_res, pair);
  CHECK_FALSE(fail_res.has_value());
  CHECK(mgr.ActiveModules().empty());
  CHECK(s_deactivated == 1);

  CHECK(app_res->Shutdown().has_value());
}
