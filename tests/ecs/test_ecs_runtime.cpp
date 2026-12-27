#include <doctest.h>

#include <memory>
#include <string_view>
#include <vector>

#include <mosaic/app/app.hpp>
#include <mosaic/ecs/ecs_runtime.hpp>
#include <mosaic/ecs/system.hpp>

namespace {

struct TestRuntimeService {
  int ticks = 0;
  f32 last_dt = 0.0f;
};

class TestRuntimeTickSystem final : public mosaic::ecs::System {
public:
  [[nodiscard]] mosaic::ecs::SystemDescription Describe() const override {
    mosaic::ecs::SystemDescription desc;
    desc.name = "test_ecs_runtime.tick";
    desc.phase = mosaic::ecs::SystemPhase::Update;
    desc.domain = mosaic::ecs::SystemDomain::Simulation;
    desc.write_resources = mosaic::ecs::ResourceIds<TestRuntimeService>();
    return desc;
  }

  void Execute(mosaic::ecs::SystemContext &ctx) override {
    auto *svc = ctx.resources.TryGet<TestRuntimeService>();
    if (svc != nullptr) {
      ++svc->ticks;
      svc->last_dt = ctx.dt;
    }
  }
};

} /* namespace */

TEST_SUITE("EcsRuntime") {

  TEST_CASE("EcsRuntime attaches to App, sees its services, and runs ECS system "
            "on StepFixed") {
    mosaic::AppConfig cfg;
    cfg.worker_threads = 0u;
    cfg.serial_mode = true;

    auto app_res = mosaic::App::Create(cfg);
    REQUIRE(app_res.has_value());
    mosaic::App app = std::move(*app_res);

    TestRuntimeService service;
    REQUIRE(app.Provide(&service).has_value());

    mosaic::ecs::EcsRuntime runtime;
    REQUIRE(runtime.RegisterSystem(std::make_unique<TestRuntimeTickSystem>()).has_value());

    REQUIRE(runtime.AttachTo(app).has_value());
    REQUIRE(app.StepFixed(1.0 / 60.0).has_value());

    CHECK(service.ticks == 1);
    CHECK(service.last_dt == doctest::Approx(1.0f / 60.0f).epsilon(1e-5f));

    REQUIRE(app.Shutdown().has_value());
  }

} /* TEST_SUITE("EcsRuntime") */

namespace {

struct FixedStateProbeService {
  f32 captured_fixed_dt = 0.0f;
  f32 captured_fixed_alpha = -1.0f;
  int runs = 0;
};

class FixedStateProbeSystem final : public mosaic::ecs::System {
public:
  [[nodiscard]] mosaic::ecs::SystemDescription Describe() const override {
    mosaic::ecs::SystemDescription desc;
    desc.name = "test_ecs_runtime.fixed_state_probe";
    desc.phase = mosaic::ecs::SystemPhase::Update;
    desc.domain = mosaic::ecs::SystemDomain::Simulation;
    desc.write_resources = mosaic::ecs::ResourceIds<FixedStateProbeService>();
    return desc;
  }

  void Execute(mosaic::ecs::SystemContext &ctx) override {
    auto *svc = ctx.resources.TryGet<FixedStateProbeService>();
    if (svc != nullptr) {
      svc->captured_fixed_dt = ctx.fixed_dt;
      svc->captured_fixed_alpha = ctx.fixed_alpha;
      ++svc->runs;
    }
  }
};

} /* namespace */

TEST_CASE(
    "App::SetFixedTimestepState propagates FixedDeltaSeconds and FixedAlpha into EcsRuntime") {
  mosaic::AppConfig cfg;
  cfg.worker_threads = 0u;
  cfg.serial_mode = true;

  auto app_res = mosaic::App::Create(cfg);
  REQUIRE(app_res.has_value());
  mosaic::App app = std::move(*app_res);

  FixedStateProbeService probe;
  REQUIRE(app.Provide(&probe).has_value());

  mosaic::ecs::EcsRuntime runtime;
  REQUIRE(runtime.Scheduler().Register(std::make_unique<FixedStateProbeSystem>()).has_value());
  REQUIRE(runtime.AttachTo(app).has_value());

  constexpr f64 kFixedDt = 1.0 / 60.0;
  constexpr f64 kAlpha = 0.375;
  app.SetFixedTimestepState(kFixedDt, kAlpha);
  CHECK(app.FixedDeltaSeconds() == doctest::Approx(kFixedDt));
  CHECK(app.FixedAlpha() == doctest::Approx(kAlpha));

  REQUIRE(app.StepFixed(kFixedDt).has_value());
  CHECK(probe.runs == 1);
  CHECK(probe.captured_fixed_dt == doctest::Approx(static_cast<f32>(kFixedDt)).epsilon(1e-5f));
  CHECK(probe.captured_fixed_alpha == doctest::Approx(static_cast<f32>(kAlpha)).epsilon(1e-5f));

  REQUIRE(app.Shutdown().has_value());
}

TEST_CASE("EcsRuntime attachment is scoped to both the runtime and the App") {
  mosaic::AppConfig cfg;
  cfg.serial_mode = true;
  cfg.install_crash_handler = false;
  auto app_res = mosaic::App::Create(cfg);
  REQUIRE(app_res.has_value());
  auto app = std::make_unique<mosaic::App>(std::move(*app_res));
  FixedStateProbeService probe;
  REQUIRE(app->Provide(&probe).has_value());

  {
    mosaic::ecs::EcsRuntime runtime;
    REQUIRE(runtime.RegisterSystem(std::make_unique<FixedStateProbeSystem>()).has_value());
    REQUIRE(runtime.AttachTo(*app).has_value());
    CHECK_FALSE(runtime.AttachTo(*app).has_value());
    REQUIRE(app->StepFixed(0.01).has_value());
    CHECK(probe.runs == 1);
  }
  /* The destroyed runtime left no dangling callbacks. */
  REQUIRE(app->StepFixed(0.01).has_value());
  CHECK(probe.runs == 1);

  mosaic::ecs::EcsRuntime outlives_app;
  REQUIRE(outlives_app.AttachTo(*app).has_value());
  CHECK(outlives_app.Resources().TryGet<FixedStateProbeService>() == &probe);
  outlives_app.Detach();
  CHECK(outlives_app.Resources().TryGet<FixedStateProbeService>() == nullptr);
  REQUIRE(outlives_app.AttachTo(*app).has_value());
  app.reset();
}

namespace {
struct Ping {
  static constexpr std::string_view kEventName = "test_ecs_runtime.ping";
  int step = 0;
};
} /* namespace */

TEST_CASE("EcsRuntime swaps its event queue at the start of every fixed step") {
  struct PingSystem final : mosaic::ecs::System {
    std::vector<std::vector<int>> &seen;
    explicit PingSystem(std::vector<std::vector<int>> &s) : seen(s) {}
    mosaic::ecs::SystemDescription Describe() const override {
      return {.name = "test_ecs_runtime.ping", .phase = mosaic::ecs::SystemPhase::Update};
    }
    void Execute(mosaic::ecs::SystemContext &ctx) override {
      auto &events = ctx.resources.Get<mosaic::ecs::EventQueue>();
      std::vector<int> &now = seen.emplace_back();
      for (const Ping &ping : events.Read<Ping>())
        now.push_back(ping.step);
      events.Publish(Ping{static_cast<int>(seen.size())});
    }
  };

  mosaic::AppConfig cfg;
  cfg.serial_mode = true;
  cfg.install_crash_handler = false;
  auto app = mosaic::App::Create(cfg);
  REQUIRE(app.has_value());
  std::vector<std::vector<int>> seen;
  mosaic::ecs::EcsRuntime runtime;
  REQUIRE(runtime.RegisterSystem(std::make_unique<PingSystem>(seen)).has_value());
  REQUIRE(runtime.AttachTo(*app).has_value());
  for (int i = 0; i < 3; ++i)
    REQUIRE(app->StepFixed(1.0 / 60.0).has_value());
  CHECK(seen == std::vector<std::vector<int>>{{}, {1}, {2}});
}

TEST_CASE("EcsRuntime teardown: resources and systems outlive no dangling EventQueue") {
  struct TeardownResource {
    mosaic::ecs::ResourceContext *resources = nullptr;
    bool *saw_null_after_detach = nullptr;
    ~TeardownResource() {
      if (resources && saw_null_after_detach)
        *saw_null_after_detach = (resources->TryGet<mosaic::ecs::EventQueue>() == nullptr);
    }
  };
  struct TeardownSystem final : mosaic::ecs::System {
    mosaic::ecs::EventQueue *events = nullptr;
    bool *events_usable = nullptr;
    TeardownSystem(mosaic::ecs::EventQueue *q, bool *ok) : events(q), events_usable(ok) {}
    ~TeardownSystem() override {
      if (events && events_usable) {
        events->Publish(Ping{99});
        *events_usable = true;
      }
    }
    mosaic::ecs::SystemDescription Describe() const override {
      return {.name = "test_ecs_runtime.teardown", .phase = mosaic::ecs::SystemPhase::Update};
    }
    void Execute(mosaic::ecs::SystemContext &) override {}
  };

  mosaic::AppConfig cfg;
  cfg.serial_mode = true;
  cfg.install_crash_handler = false;
  auto app = mosaic::App::Create(cfg);
  REQUIRE(app.has_value());

  bool saw_null_after_detach = false;
  bool events_usable = false;
  {
    mosaic::ecs::EcsRuntime runtime;
    REQUIRE(runtime.AttachTo(*app).has_value());
    CHECK(runtime.Resources().TryGet<mosaic::ecs::EventQueue>() == &runtime.Events());
    runtime.Resources().Add<TeardownResource>(0u, &runtime.Resources(), &saw_null_after_detach);
    REQUIRE(
        runtime.RegisterSystem(std::make_unique<TeardownSystem>(&runtime.Events(), &events_usable))
            .has_value());
  }
  CHECK(saw_null_after_detach);
  CHECK(events_usable);
}
