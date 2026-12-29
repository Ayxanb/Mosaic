#include <doctest.h>

#include <array>
#include <atomic>
#include <cmath>
#include <limits>
#include <string>
#include <vector>

#include <mosaic/app/runtime_host.hpp>
#include <mosaic/base/logging.hpp>
#include <mosaic/core/crash_reporter.hpp>
#include <mosaic/core/frame_allocator.hpp>
#include <mosaic/platform/platform.hpp>

namespace {

struct CounterService {
  u32 fixed_ticks = 0u;
  u32 update_ticks = 0u;
};

} /* namespace */

TEST_CASE("mosaic::FixedTimestepClock clamping, max_substeps cap, and alpha "
          "math") {
  SUBCASE("Non-positive and non-finite deltas are clamped to zero") {
    mosaic::FixedTimestepClock clock;
    clock.Reset(0.02, 0.25, 8u);

    const f64 invalid_dts[] = {
        0.0,
        -0.5,
        std::numeric_limits<f64>::quiet_NaN(),
        std::numeric_limits<f64>::infinity(),
        -std::numeric_limits<f64>::infinity(),
    };

    for (const f64 dt : invalid_dts) {
      CHECK(clock.Advance(dt) == 0u);
      CHECK(clock.last_clamped_dt == doctest::Approx(0.0));
      CHECK(clock.alpha == doctest::Approx(0.0));
      CHECK(clock.total_steps == 0u);
    }
  }

  SUBCASE("Accumulator advances substeps and computes exact alpha in [0, 1)") {
    mosaic::FixedTimestepClock clock;
    /* Use power-of-two fixed_dt (1/64 s = 0.015625) for exact binary math. */
    constexpr f64 kStep = 1.0 / 64.0;
    clock.Reset(kStep, 0.25, 8u);

    /* Half a fixed step: 0 substeps, alpha = 0.5. */
    CHECK(clock.Advance(kStep * 0.5) == 0u);
    CHECK(clock.last_clamped_dt == doctest::Approx(kStep * 0.5));
    CHECK(clock.alpha == doctest::Approx(0.5));
    CHECK(clock.total_steps == 0u);

    /* Add 0.75 * step -> total 1.25 * step -> 1 substep, alpha = 0.25. */
    CHECK(clock.Advance(kStep * 0.75) == 1u);
    CHECK(clock.alpha == doctest::Approx(0.25));
    CHECK(clock.total_steps == 1u);
    CHECK(clock.elapsed_seconds == doctest::Approx(kStep * 1.25));

    /* Add 2.75 * step -> total 3.0 * step -> 3 substeps, alpha = 0.0. */
    CHECK(clock.Advance(kStep * 2.75) == 3u);
    CHECK(clock.alpha == doctest::Approx(0.0));
    CHECK(clock.total_steps == 4u);
    CHECK(clock.elapsed_seconds == doctest::Approx(kStep * 4.0));
  }

  SUBCASE("Spiral-of-death clamp limits raw_dt to max_frame_dt") {
    mosaic::FixedTimestepClock clock;
    constexpr f64 kStep = 1.0 / 64.0;
    constexpr f64 kClamp = kStep * 5.0;
    clock.Reset(kStep, kClamp, 16u);

    /* Raw dt of 2.0s clamps to 5 * kStep -> 5 substeps. */
    const u32 steps = clock.Advance(2.0);
    CHECK(steps == 5u);
    CHECK(clock.last_clamped_dt == doctest::Approx(kClamp));
    CHECK(clock.elapsed_seconds == doctest::Approx(kClamp));
    CHECK(clock.total_steps == 5u);
    CHECK(clock.alpha == doctest::Approx(0.0));
  }

  SUBCASE("max_substeps caps substeps per frame and drains excess backlog") {
    mosaic::FixedTimestepClock clock;
    constexpr f64 kStep = 1.0 / 64.0;
    clock.Reset(kStep, 0.50, 4u);

    /* 0.50s would be 32 substeps, capped at 4 and backlog drained to 0. */
    const u32 steps = clock.Advance(0.50);
    CHECK(steps == 4u);
    CHECK(clock.total_steps == 4u);
    CHECK(clock.alpha == doctest::Approx(0.0));

    /* Next tiny frame must not carry over the dropped backlog. */
    CHECK(clock.Advance(kStep * 0.25) == 0u);
    CHECK(clock.alpha == doctest::Approx(0.25));
  }
}

TEST_CASE("mosaic::RuntimeHost headless lifecycle ordering and max_frames") {
  mosaic::RuntimeHost host;
  mosaic::RuntimeHostConfig cfg;
  cfg.headless = true;
  cfg.max_frames = 5u;
  cfg.fixed_dt = 0.001;
  cfg.target_fps = 250.0;
  cfg.parse_cli = false;

  std::vector<std::string> trace;
  u32 fixed_calls = 0u;
  u32 update_calls = 0u;
  u32 render_calls = 0u;

  mosaic::RuntimeHostCallbacks cb;
  cb.on_init = [&](mosaic::RuntimeHost &h) -> mosaic::VoidResult {
    CHECK_FALSE(h.HasWindow());
    CHECK(h.GetNativeWindowHandle() == nullptr);
    trace.push_back("init");
    return {};
  };
  cb.on_fixed_update = [&](mosaic::RuntimeHost &, f64 dt) {
    CHECK(dt == doctest::Approx(0.001));
    ++fixed_calls;
    trace.push_back("fixed");
  };
  cb.on_update = [&](mosaic::RuntimeHost &, const mosaic::RuntimeFrameState &state) {
    CHECK(state.alpha >= 0.0);
    CHECK(state.alpha < 1.0);
    ++update_calls;
    trace.push_back("update");
  };
  cb.on_render = [&](mosaic::RuntimeHost &, const mosaic::RuntimeFrameState &) {
    ++render_calls;
    trace.push_back("render");
  };
  cb.on_shutdown = [&](mosaic::RuntimeHost &) { trace.push_back("shutdown"); };

  const mosaic::VoidResult res = host.Run(cfg, std::move(cb));
  REQUIRE(res.has_value());
  CHECK(host.ExitCode() == 0);
  CHECK(host.FrameState().frame_index == 5u);
  CHECK(update_calls == 5u);
  CHECK(render_calls == 5u);
  CHECK(fixed_calls > 0u);

  REQUIRE(trace.size() >= 12u);
  CHECK(trace.front() == "init");
  CHECK(trace.back() == "shutdown");

  /* Verify every update is immediately followed by render, and every fixed
   * substep precedes update within its frame. */
  bool saw_fixed_before_update = false;
  for (std::size_t i = 1u; i + 1u < trace.size(); ++i) {
    if (trace[i] == "update") {
      CHECK(trace[i + 1u] == "render");
      if (trace[i - 1u] == "fixed") {
        saw_fixed_before_update = true;
      }
    }
  }
  CHECK(saw_fixed_before_update);
}

namespace {
struct BoundState {
  std::string trace;
  u64 fail_at = ~u64{0};

  mosaic::VoidResult OnInit(mosaic::RuntimeHost &) {
    trace += 'i';
    return {};
  }
  void OnUpdate(mosaic::RuntimeHost &, const mosaic::RuntimeFrameState &) { trace += 'u'; }
  mosaic::VoidResult OnRender(mosaic::RuntimeHost &, const mosaic::RuntimeFrameState &frame) {
    trace += 'r';
    if (frame.frame_index == fail_at) {
      return std::unexpected(
          mosaic::Error{mosaic::ErrorCategory::DeviceFailure, "render went wrong"});
    }
    return {};
  }
  void OnShutdown(mosaic::RuntimeHost &) { trace += 's'; }
};
} /* namespace */

TEST_CASE("BindCallbacks forwards to the methods a state has, and ends the run on their error") {
  mosaic::RuntimeHostConfig cfg;
  cfg.headless = true;
  cfg.max_frames = 3u;
  cfg.parse_cli = false;

  BoundState state;
  auto callbacks = mosaic::BindCallbacks(state);
  CHECK_FALSE(callbacks.on_resize);
  CHECK_FALSE(callbacks.on_fixed_update);
  mosaic::RuntimeHost host;
  REQUIRE(host.Run(cfg, std::move(callbacks)).has_value());
  CHECK(state.trace == "iurururs");

  BoundState failing;
  failing.fail_at = 1u;
  mosaic::RuntimeHost failing_host;
  const auto run = failing_host.Run(cfg, mosaic::BindCallbacks(failing));
  REQUIRE_FALSE(run.has_value());
  CHECK(run.error().message.contains("render went wrong"));
  CHECK(failing_host.ExitCode() == 1);
  CHECK(failing.trace == "iururs");
}

TEST_CASE("mosaic::RuntimeHost RequestExit stops loop with custom exit code") {
  mosaic::RuntimeHost host;
  mosaic::RuntimeHostConfig cfg;
  cfg.headless = true;
  cfg.max_frames = 100u;
  cfg.parse_cli = false;

  u32 updates = 0u;
  bool shutdown_called = false;

  mosaic::RuntimeHostCallbacks cb;
  cb.on_update = [&](mosaic::RuntimeHost &h, const mosaic::RuntimeFrameState &state) {
    ++updates;
    if (state.frame_index == 2u) {
      h.RequestExit(42);
    }
  };
  cb.on_shutdown = [&](mosaic::RuntimeHost &) { shutdown_called = true; };

  const mosaic::VoidResult res = host.Run(cfg, std::move(cb));
  REQUIRE(res.has_value());
  CHECK(host.IsExitRequested());
  CHECK(host.ExitCode() == 42);
  CHECK(updates == 3u);
  CHECK(shutdown_called);
}

TEST_CASE("mosaic::RuntimeHost CLI overrides headless, max-frames, fixed-dt, "
          "and log-level") {
  const mosaic::logging::Priority saved_priority =
      mosaic::logging::g_min_priority.load(std::memory_order_relaxed);

  const std::array<const char *, 10> argv = {
      "mosaic_test", "--headless",  "--max-frames", "3",           "--fixed-dt",
      "0.02",        "--log-level", "warn",         "--width=800", "--height=600",
  };

  mosaic::RuntimeHost host;
  mosaic::RuntimeHostConfig cfg;
  cfg.headless = false;
  cfg.max_frames = 50u;
  cfg.fixed_dt = 1.0 / 60.0;
  cfg.parse_cli = true;

  u32 frames_seen = 0u;
  mosaic::logging::Priority applied_priority = saved_priority;
  mosaic::RuntimeHostCallbacks cb;
  cb.on_update = [&](mosaic::RuntimeHost &h, const mosaic::RuntimeFrameState &) {
    CHECK(h.Config().headless);
    CHECK(h.Config().width == 800u);
    CHECK(h.Config().height == 600u);
    CHECK(h.Config().max_frames == 3u);
    CHECK(h.Config().fixed_dt == doctest::Approx(0.02));
    applied_priority = mosaic::logging::g_min_priority.load(std::memory_order_relaxed);
    ++frames_seen;
  };

  const mosaic::VoidResult res =
      host.Run(cfg, std::move(cb), static_cast<int>(argv.size()), argv.data());

  const mosaic::logging::Priority restored_priority =
      mosaic::logging::g_min_priority.load(std::memory_order_relaxed);
  mosaic::logging::g_min_priority.store(saved_priority, std::memory_order_relaxed);

  REQUIRE(res.has_value());
  CHECK(frames_seen == 3u);
  CHECK(host.FrameState().frame_index == 3u);
  CHECK(applied_priority == mosaic::logging::Priority::Warning);
  CHECK(restored_priority == saved_priority);
}

TEST_CASE("mosaic::RuntimeHost --log spec sets category levels for the session only") {
  mosaic::logging::LogCategory *app_cat = mosaic::logging::FindCategory("App");
  REQUIRE(app_cat != nullptr);
  const mosaic::logging::Priority saved_cat = app_cat->GetMinPriority();

  const std::array<const char *, 5> argv = {"mosaic_test", "--headless", "--max-frames", "1",
                                            "--log=App:error"};
  mosaic::RuntimeHost host;
  mosaic::RuntimeHostConfig cfg;
  cfg.default_log_file = false;
  mosaic::logging::Priority applied = saved_cat;
  mosaic::RuntimeHostCallbacks cb;
  cb.on_update = [&](mosaic::RuntimeHost &, const mosaic::RuntimeFrameState &) {
    applied = app_cat->GetMinPriority();
  };
  const mosaic::VoidResult res =
      host.Run(cfg, std::move(cb), static_cast<int>(argv.size()), argv.data());
  REQUIRE(res.has_value());
  CHECK(applied == mosaic::logging::Priority::Error);
  CHECK(app_cat->GetMinPriority() == saved_cat);

  const std::array<const char *, 4> bad_argv = {"mosaic_test", "--headless",
                                                "--log=NoSuchCategory:debug", "--max-frames=1"};
  mosaic::RuntimeHost bad_host;
  const mosaic::VoidResult bad =
      bad_host.Run(cfg, {}, static_cast<int>(bad_argv.size()), bad_argv.data());
  REQUIRE_FALSE(bad.has_value());
  CHECK(bad.error().message.find("NoSuchCategory") != std::string::npos);
}

TEST_CASE("mosaic::RuntimeHost App service and schedule registration in "
          "on_init") {
  mosaic::RuntimeHost host;
  mosaic::RuntimeHostConfig cfg;
  cfg.headless = true;
  cfg.max_frames = 4u;
  cfg.fixed_dt = 0.01;
  cfg.parse_cli = false;
  cfg.auto_step_schedule = false; /* on_update steps the App itself */

  CounterService counter;

  mosaic::RuntimeHostCallbacks cb;
  cb.on_init = [&](mosaic::RuntimeHost &h) -> mosaic::VoidResult {
    mosaic::App &app = h.GetApp();
    if (mosaic::VoidResult r = app.Provide(&counter); !r) {
      return r;
    }
    if (mosaic::VoidResult r = app.MainSchedule().AddStage("Simulation"); !r) {
      return r;
    }
    if (mosaic::VoidResult r =
            app.MainSchedule().AddSystem("Simulation", "TickCounter",
                                         [](mosaic::App &a) -> mosaic::VoidResult {
                                           auto *svc = a.Query<CounterService>();
                                           REQUIRE(svc != nullptr);
                                           ++svc->fixed_ticks;
                                           return {};
                                         });
        !r) {
      return r;
    }
    return app.MainSchedule().Compile();
  };
  cb.on_update = [&](mosaic::RuntimeHost &h, const mosaic::RuntimeFrameState &state) {
    ++counter.update_ticks;
    const mosaic::VoidResult step_res = h.GetApp().StepFixed(state.fixed_dt);
    REQUIRE(step_res.has_value());
  };

  const mosaic::VoidResult res = host.Run(cfg, std::move(cb));
  REQUIRE(res.has_value());
  CHECK(counter.update_ticks == 4u);
  CHECK(counter.fixed_ticks == 4u);
}

TEST_CASE("mosaic::RuntimeHost propagates on_init failure cleanly") {
  mosaic::RuntimeHost host;
  mosaic::RuntimeHostConfig cfg;
  cfg.headless = true;
  cfg.max_frames = 5u;
  cfg.parse_cli = false;

  bool update_ran = false;
  mosaic::RuntimeHostCallbacks cb;
  cb.on_init = [](mosaic::RuntimeHost &) -> mosaic::VoidResult {
    return std::unexpected(mosaic::Error{mosaic::ErrorCategory::DeviceFailure, "init failed"});
  };
  cb.on_update = [&](mosaic::RuntimeHost &, const mosaic::RuntimeFrameState &) {
    update_ran = true;
  };

  const mosaic::VoidResult res = host.Run(cfg, std::move(cb));
  REQUIRE_FALSE(res.has_value());
  CHECK(res.error().category == mosaic::ErrorCategory::DeviceFailure);
  CHECK(res.error().message == "init failed");
  CHECK_FALSE(update_ran);
}

TEST_CASE("mosaic::RuntimeHost invokes on_shutdown when on_init fails partway "
          "through") {
  struct PartialGameResource {
    bool alive = true;
  };

  mosaic::RuntimeHost host;
  mosaic::RuntimeHostConfig cfg;
  cfg.headless = true;
  cfg.max_frames = 5u;
  cfg.parse_cli = false;

  bool partial_resource_acquired = false;
  bool partial_resource_cleaned = false;
  u32 shutdown_calls = 0u;
  bool update_ran = false;

  mosaic::RuntimeHostCallbacks cb;
  cb.on_init = [&](mosaic::RuntimeHost &h) -> mosaic::VoidResult {
    auto res = h.GetApp().EmplaceResource<PartialGameResource>();
    REQUIRE(res.has_value());
    partial_resource_acquired = true;
    return std::unexpected(
        mosaic::Error{mosaic::ErrorCategory::DeviceFailure, "secondary subsystem failed"});
  };
  cb.on_update = [&](mosaic::RuntimeHost &, const mosaic::RuntimeFrameState &) {
    update_ran = true;
  };
  cb.on_shutdown = [&](mosaic::RuntimeHost &h) {
    ++shutdown_calls;
    auto *res = h.GetApp().Query<PartialGameResource>();
    if (res != nullptr && res->alive) {
      res->alive = false;
      partial_resource_cleaned = true;
    }
  };

  const mosaic::VoidResult res = host.Run(cfg, std::move(cb));
  REQUIRE_FALSE(res.has_value());
  CHECK(res.error().category == mosaic::ErrorCategory::DeviceFailure);
  CHECK(res.error().message == "secondary subsystem failed");
  CHECK(partial_resource_acquired);
  CHECK(partial_resource_cleaned);
  CHECK(shutdown_calls == 1u);
  CHECK_FALSE(update_ran);
}

TEST_CASE("mosaic::RuntimeHost resets WorkerFrameArena per frame without "
          "mid-frame double-reset") {
  mosaic::RuntimeHost host;
  mosaic::RuntimeHostConfig cfg;
  cfg.headless = true;
  cfg.max_frames = 12u;
  cfg.fixed_dt = 0.01;
  cfg.parse_cli = false;
  cfg.app_config.worker_threads = 2u;
  cfg.app_config.install_crash_handler = false;

  std::atomic<u32> worker_alloc_ok{0u};
  std::atomic<u32> worker_alloc_fail{0u};
  u64 observed_frame_mismatches = 0u;

  mosaic::RuntimeHostCallbacks cb;
  cb.on_init = [&](mosaic::RuntimeHost &h) -> mosaic::VoidResult {
    auto &sched = h.GetApp().MainSchedule();
    if (auto r = mosaic::RegisterRealtimeStages(sched); !r) {
      return r;
    }
    auto alloc_system = [&](mosaic::App &) -> mosaic::VoidResult {
      if (mosaic::WorkerFrameArena *wa = mosaic::WorkerFrameArena::Get(); wa != nullptr) {
        /* Allocate 64 KiB per tick; 12 frames * 64 KiB = 768 KiB > 256 KiB
         * arena, proving ResetWorkerFrameArenas reclaims each frame. */
        void *p = wa->Alloc(64u * 1024u, 64u);
        if (p != nullptr) {
          worker_alloc_ok.fetch_add(1u, std::memory_order_relaxed);
        } else {
          worker_alloc_fail.fetch_add(1u, std::memory_order_relaxed);
        }
      }
      return {};
    };
    if (auto r = sched.AddSystem("Update", "WorkerScratchA", alloc_system, true); !r) {
      return r;
    }
    if (auto r = sched.AddSystem("Update", "WorkerScratchB", alloc_system, true); !r) {
      return r;
    }
    return sched.Compile();
  };
  cb.on_update = [&](mosaic::RuntimeHost &h, const mosaic::RuntimeFrameState &state) {
    /* App::FrameIndex() must stay pinned to the host frame index during the
     * frame even after the fixed stages ran. */
    if (h.GetApp().FrameIndex() != state.frame_index) {
      ++observed_frame_mismatches;
    }
  };

  const mosaic::VoidResult res = host.Run(cfg, std::move(cb));
  REQUIRE(res.has_value());
  CHECK(host.FrameState().frame_index == 12u);
  CHECK(observed_frame_mismatches == 0u);
  CHECK(worker_alloc_fail.load() == 0u);
}

TEST_CASE("mosaic::RuntimeHost releases the crash handler it installed") {
  mosaic::crash::Uninstall();

  mosaic::RuntimeHostConfig cfg;
  cfg.headless = true;
  cfg.max_frames = 1u;
  cfg.parse_cli = false;
  cfg.title = "Unused title";
  cfg.app_config.app_name = "MosaicTests";

  mosaic::RuntimeHostCallbacks cb;
  cb.on_update = [](mosaic::RuntimeHost &, const mosaic::RuntimeFrameState &) {
    CHECK(mosaic::crash::IsInstalled());
    CHECK(mosaic::crash::CrashDumpDir().find("MosaicTests") != std::string::npos);
  };
  mosaic::RuntimeHost host;
  REQUIRE(host.Run(cfg, std::move(cb)).has_value());
  CHECK_FALSE(mosaic::crash::IsInstalled());
}

TEST_CASE("mosaic::RuntimeHost resolves one target_fps from host, app and command line") {
  struct Case {
    f64 host_fps;
    f64 app_fps;
    const char *cli;
    f64 expected;
  };
  const Case cases[] = {
      {0.0, 500.0, nullptr, 500.0},
      {1000.0, 500.0, nullptr, 1000.0},
      {1000.0, 500.0, "--target-fps=0", 0.0},
  };
  for (const Case &c : cases) {
    mosaic::RuntimeHostConfig cfg;
    cfg.headless = true;
    cfg.max_frames = 1u;
    cfg.target_fps = c.host_fps;
    cfg.app_config.target_fps = c.app_fps;
    cfg.app_config.install_crash_handler = false;

    f64 app_fps = -1.0;
    mosaic::RuntimeHostCallbacks cb;
    cb.on_update = [&](mosaic::RuntimeHost &h, const mosaic::RuntimeFrameState &) {
      app_fps = h.GetApp().TargetFps();
    };
    const std::array<const char *, 2> argv = {"mosaic_test", c.cli};
    mosaic::RuntimeHost host;
    REQUIRE(host.Run(cfg, std::move(cb), c.cli ? 2 : 1, argv.data()).has_value());
    CHECK(app_fps == doctest::Approx(c.expected));
    CHECK(host.Config().target_fps == doctest::Approx(c.expected));
  }
}

TEST_CASE("mosaic::RuntimeHost rejects a frame limit that is no number") {
  mosaic::RuntimeHostConfig cfg;
  cfg.headless = true;
  cfg.max_frames = 1u;
  cfg.minimized_fps = -1.0;
  mosaic::RuntimeHost host;
  CHECK_FALSE(host.Run(cfg, {}).has_value());
}

TEST_CASE("mosaic::RuntimeHost steps the schedule by cadence without setup code") {
  mosaic::RuntimeHostConfig cfg;
  cfg.headless = true;
  cfg.max_frames = 2u;
  cfg.fixed_dt = 0.01;
  cfg.parse_cli = false;
  cfg.app_config.install_crash_handler = false;

  std::string order;
  mosaic::RuntimeHostCallbacks cb;
  cb.on_init = [&](mosaic::RuntimeHost &h) -> mosaic::VoidResult {
    auto &sched = h.GetApp().MainSchedule();
    MOSAIC_TRY(mosaic::RegisterRealtimeStages(sched));
    for (const auto &[stage, tag] : {std::pair{"Input", 'i'}, std::pair{"Update", 'f'},
                                     std::pair{"FrameUpdate", 'u'}, std::pair{"Render", 'r'}}) {
      MOSAIC_TRY(
          sched.AddSystem(stage, "trace", [&order, tag](mosaic::App &) -> mosaic::VoidResult {
            order.push_back(tag);
            return {};
          }));
    }
    return {}; /* deliberately not compiled: the host does it */
  };
  cb.on_fixed_update = [&](mosaic::RuntimeHost &, f64) { order.push_back('F'); };
  cb.on_update = [&](mosaic::RuntimeHost &, const mosaic::RuntimeFrameState &) {
    order.push_back('U');
  };
  cb.on_render = [&](mosaic::RuntimeHost &, const mosaic::RuntimeFrameState &) {
    order.push_back('R');
  };

  mosaic::RuntimeHost host;
  REQUIRE(host.Run(cfg, std::move(cb)).has_value());
  CHECK(order == "ifFuUrRifFuUrR");
}

TEST_CASE("mosaic::RuntimeHost keeps the category levels set before Run and dumps the schedule") {
  static mosaic::logging::LogCategory category("RunHostKeep");
  category.SetMinPriority(mosaic::logging::Priority::Error);

  struct StageSink final : mosaic::logging::Sink {
    std::atomic<u32> stages{0u};
    void Write(mosaic::logging::Priority, std::string_view line) override {
      if (line.find("Schedule stage: ") != std::string_view::npos)
        stages.fetch_add(1u);
    }
  } sink;
  mosaic::logging::AddSink(&sink);

  mosaic::RuntimeHostConfig cfg;
  cfg.headless = true;
  cfg.max_frames = 1u;
  cfg.default_log_file = false;
  cfg.log_spec = "RunHostKeep:debug";
  cfg.app_config.dump_graphs = true;
  mosaic::RuntimeHost host;
  mosaic::RuntimeHostCallbacks callbacks;
  callbacks.on_init = [](mosaic::RuntimeHost &h) -> mosaic::VoidResult {
    return mosaic::RegisterRealtimeStages(h.GetApp().MainSchedule());
  };
  callbacks.on_update = [](mosaic::RuntimeHost &, const mosaic::RuntimeFrameState &) {
    mosaic::logging::Flush();
  };
  REQUIRE(host.Run(cfg, std::move(callbacks)).has_value());
  mosaic::logging::RemoveSink(&sink);

  CHECK(category.GetMinPriority() == mosaic::logging::Priority::Error);
  CHECK(sink.stages.load() > 0u);
}

TEST_CASE("mosaic::RuntimeHost validates minimized_fps bounds and handles uninitialized logging") {
  const f64 invalid_fps[] = {
      1.0e-300,
      0.5,
      10000.1,
      std::numeric_limits<f64>::quiet_NaN(),
      std::numeric_limits<f64>::infinity(),
      -std::numeric_limits<f64>::infinity(),
  };
  for (const f64 fps : invalid_fps) {
    mosaic::RuntimeHostConfig cfg;
    cfg.headless = true;
    cfg.max_frames = 1u;
    cfg.parse_cli = false;
    cfg.default_log_file = false;
    cfg.minimized_fps = fps;
    mosaic::RuntimeHost host;
    const mosaic::VoidResult res = host.Run(cfg, {});
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().category == mosaic::ErrorCategory::InvalidArgument);
  }

  /* Valid boundary values (0.0 and [1.0, 10000.0]) must succeed. */
  for (const f64 fps : {0.0, 1.0, 10000.0}) {
    mosaic::RuntimeHostConfig cfg;
    cfg.headless = true;
    cfg.max_frames = 1u;
    cfg.parse_cli = false;
    cfg.default_log_file = false;
    cfg.minimized_fps = fps;
    cfg.app_config.install_crash_handler = false;
    mosaic::RuntimeHost host;
    CHECK(host.Run(cfg, {}).has_value());
  }

  /* Verify ApplyLevelSpec and log_level_guard run safely when App owns logging init/shutdown. */
  struct LoggingRestoreGuard {
    ~LoggingRestoreGuard() {
      if (!mosaic::logging::IsInitialized()) {
        (void)mosaic::logging::Initialize();
      }
    }
  } restore_logging;

  static mosaic::logging::LogCategory cat("RunHostLifecycle");
  cat.SetMinPriority(mosaic::logging::Priority::Warning);

  mosaic::logging::Shutdown();
  REQUIRE_FALSE(mosaic::logging::IsInitialized());

  mosaic::logging::Priority seen_in_run = mosaic::logging::Priority::Warning;
  mosaic::RuntimeHostConfig cfg;
  cfg.headless = true;
  cfg.max_frames = 1u;
  cfg.parse_cli = false;
  cfg.default_log_file = false;
  cfg.log_spec = "RunHostLifecycle:debug";
  cfg.app_config.install_crash_handler = false;
  cfg.app_config.log_to_console = false;

  mosaic::RuntimeHostCallbacks cb;
  cb.on_update = [&](mosaic::RuntimeHost &, const mosaic::RuntimeFrameState &) {
    CHECK(mosaic::logging::IsInitialized());
    seen_in_run = cat.GetMinPriority();
  };

  mosaic::RuntimeHost host;
  REQUIRE(host.Run(cfg, std::move(cb)).has_value());
  CHECK(seen_in_run == mosaic::logging::Priority::Debug);
  CHECK(cat.GetMinPriority() == mosaic::logging::Priority::Warning);
  CHECK_FALSE(mosaic::logging::IsInitialized());
}
