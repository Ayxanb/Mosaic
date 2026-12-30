#include <doctest.h>

#include <mosaic/app/app.hpp>
#include <mosaic/app/schedule.hpp>
#include <mosaic/core/jobsystem.hpp>

#if defined(MOSAIC_ENABLE_PHYSICS) && MOSAIC_ENABLE_PHYSICS
#include "test_services.hpp"
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/physics/components.hpp>
#include <mosaic/physics/scene.hpp>
#include <mosaic/ecs/transforms.hpp>
#endif

#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <string_view>
#include <thread>

using namespace mosaic;

namespace {

struct ScopedJobSystem {
  explicit ScopedJobSystem(u32 workers) {
    jobsystem::Shutdown();
    REQUIRE(jobsystem::Initialize(workers));
  }
  ~ScopedJobSystem() {
    jobsystem::Shutdown();
    (void)jobsystem::Initialize();
  }
};

struct JobSystemRestoreGuard {
  JobSystemRestoreGuard() { jobsystem::Shutdown(); }
  ~JobSystemRestoreGuard() {
    jobsystem::Shutdown();
    (void)jobsystem::Initialize();
  }
};

} /* namespace */

TEST_CASE("Chase-Lev JobSystem completes high-volume micro-jobs and nested "
          "fork-joins") {
  const ScopedJobSystem pool(4);

  constexpr u32 kJobs = 12000;
  std::atomic<u64> sum{0};

  jobsystem::Counter root;
  for (u32 i = 0; i < kJobs; ++i) {
    root.Submit(
        [&, i](const jobsystem::JobArgs &) {
          if ((i % 256) == 0) {
            jobsystem::Counter nested;
            nested.Dispatch(16, 4, [&](const jobsystem::JobArgs &) {
              sum.fetch_add(1, std::memory_order_relaxed);
            });
            nested.Wait();
          }
          sum.fetch_add(1, std::memory_order_relaxed);
        },
        jobsystem::Priority::Normal);
  }
  root.Wait();

  const u64 expected = kJobs + (kJobs / 256 + (kJobs % 256 != 0)) * 16;
  CHECK(sum.load() == expected);

  const auto stats = jobsystem::GetStats();
  CHECK((stats.pop_own_successes + stats.steal_successes) > 0);
}

TEST_CASE("JobSystem supports all priority lanes and main-thread pinned queue") {
  const ScopedJobSystem pool(2);

  std::atomic<int> completed{0};
  jobsystem::Counter ctr;
  for (int i = 0; i < 64; ++i) {
    ctr.Submit([&](const jobsystem::JobArgs &) { completed.fetch_add(1); },
               jobsystem::Priority::Background);
    ctr.Submit([&](const jobsystem::JobArgs &) { completed.fetch_add(1); },
               jobsystem::Priority::Normal);
    ctr.Submit([&](const jobsystem::JobArgs &) { completed.fetch_add(1); },
               jobsystem::Priority::High);
  }
  ctr.Wait();
  CHECK(completed.load() == 192);

  std::atomic<int> main_ran{0};
  jobsystem::Counter push_ctr;
  push_ctr.Dispatch(8, 1, [&](const jobsystem::JobArgs &) {
    jobsystem::SubmitMainThread([&] {
      CHECK(jobsystem::IsMainThread());
      main_ran.fetch_add(1);
    });
  });
  push_ctr.Wait();

  CHECK(main_ran.load() == 0);
  CHECK(jobsystem::DrainMainThread() == 8);
  CHECK(main_ran.load() == 8);
}

TEST_CASE("Waiting for frame work never runs a background job on the waiting thread") {
  const ScopedJobSystem pool(2);

  /* One worker is held by a background job and the other by the frame's, so that only the waiting
     thread could take the queued background job. */
  std::atomic<bool> release{false};
  std::atomic<bool> held{false};
  std::atomic<bool> started{false};
  std::atomic<bool> ran_on_main{false};
  std::atomic<int> background_ran{0};
  jobsystem::Counter background;
  background.Submit(
      [&](const jobsystem::JobArgs &) {
        held.store(true);
        while (!release.load())
          std::this_thread::yield();
      },
      jobsystem::Priority::Background);
  while (!held.load())
    std::this_thread::yield();

  jobsystem::Counter frame;
  frame.Submit([&](const jobsystem::JobArgs &) {
    started.store(true);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  });
  while (!started.load())
    std::this_thread::yield();
  for (int i = 0; i < 4; ++i) {
    background.Submit(
        [&](const jobsystem::JobArgs &) {
          if (jobsystem::IsMainThread())
            ran_on_main.store(true);
          background_ran.fetch_add(1);
        },
        jobsystem::Priority::Background);
  }
  frame.Wait();
  CHECK_FALSE(ran_on_main.load());

  release.store(true);
  background.Wait();
  CHECK(background_ran.load() == 4);
}

#if defined(MOSAIC_ENABLE_PHYSICS) && MOSAIC_ENABLE_PHYSICS
TEST_CASE("Jolt Physics steps cleanly through the central Chase-Lev job system") {
  const ScopedJobSystem pool(2);
  TestPhysics().Shutdown();

  physics::Scene scene;
  REQUIRE(scene.Initialize());

  ecs::World world;
  const auto floor = world.Create();
  {
    auto &tr = ecs::AddTransform(world, floor);
    tr.position = {0.0f, -0.5f, 0.0f};
    auto &col = world.Add<ecs::ColliderComponent>(floor);
    col.shape = ecs::ColliderShape::Box;
    col.half_extents = {10.0f, 0.5f, 10.0f};
    auto &rb = world.Add<ecs::RigidbodyComponent>(floor);
    rb.motion_type = ecs::MotionType::Static;
  }
  const auto box = world.Create();
  {
    auto &tr = ecs::AddTransform(world, box);
    tr.position = {0.0f, 4.0f, 0.0f};
    auto &col = world.Add<ecs::ColliderComponent>(box);
    col.shape = ecs::ColliderShape::Box;
    col.half_extents = {0.5f, 0.5f, 0.5f};
    auto &rb = world.Add<ecs::RigidbodyComponent>(box);
    rb.motion_type = ecs::MotionType::Dynamic;
    rb.mass = 1.0f;
  }

  for (int i = 0; i < 30; ++i) {
    world::UpdateTransforms(world, static_cast<u64>(i));
    scene.StepFixed(world, 1.0f / 60.0f);
  }

  const auto *tr = world.TryGet<ecs::TransformComponent>(box);
  REQUIRE(tr != nullptr);
  CHECK(std::isfinite(tr->position.y));
  CHECK(tr->position.y < 3.5f);

  scene.Shutdown();
}
#endif

TEST_CASE("JobSystem handles high-frequency fixed-tick micro-batches and clean restarts") {
  for (u32 cycle = 0u; cycle < 4u; ++cycle) {
    const ScopedJobSystem pool(4u);

    constexpr u32 kTicks = 120u;
    constexpr u32 kSystemsPerTick = 8u;
    std::atomic<u64> total_runs{0u};

    for (u32 tick = 0u; tick < kTicks; ++tick) {
      jobsystem::Counter wave;
      for (u32 sys = 0u; sys < kSystemsPerTick; ++sys) {
        wave.Submit(
            [&total_runs](const jobsystem::JobArgs &) {
              total_runs.fetch_add(1u, std::memory_order_relaxed);
            },
            jobsystem::Priority::High);
      }
      wave.Wait();
    }

    CHECK(total_runs.load() == static_cast<u64>(kTicks * kSystemsPerTick));
  }
}

TEST_CASE("App and Schedule drive parallel execution directly through mosaic::jobsystem") {
  const JobSystemRestoreGuard restore;
  REQUIRE(jobsystem::GetWorkerCount() == 0u);

  /* Serial App executes Schedule::RunAll inline without spawning workers. */
  {
    AppConfig serial_cfg{};
    serial_cfg.serial_mode = true;
    serial_cfg.worker_threads = 4u;
    serial_cfg.install_crash_handler = false;

    auto app_res = App::Create(serial_cfg);
    REQUIRE(app_res.has_value());
    App &app = *app_res;

    CHECK(app.WorkerThreads() == 0u);
    CHECK_FALSE(app.ParallelEnabled());
    CHECK(jobsystem::GetWorkerCount() == 0u);

    std::atomic<u32> serial_runs{0u};
    REQUIRE(app.MainSchedule().AddStage("Sim").has_value());
    REQUIRE(app.MainSchedule()
                .AddSystem(
                    "Sim", "A",
                    [&](App &) -> VoidResult {
                      serial_runs.fetch_add(1u, std::memory_order_relaxed);
                      return {};
                    },
                    true)
                .has_value());
    REQUIRE(app.MainSchedule()
                .AddSystem(
                    "Sim", "B",
                    [&](App &) -> VoidResult {
                      serial_runs.fetch_add(1u, std::memory_order_relaxed);
                      return {};
                    },
                    true)
                .has_value());
    REQUIRE(app.MainSchedule().Compile().has_value());
    REQUIRE(app.MainSchedule().RunAll(app).has_value());
    CHECK(serial_runs.load(std::memory_order_acquire) == 2u);
    CHECK(jobsystem::GetWorkerCount() == 0u);
    CHECK(app.Shutdown().has_value());
  }

  /* Parallel App acquires mosaic::jobsystem workers and releases them on Shutdown(). */
  {
    AppConfig par_cfg{};
    par_cfg.worker_threads = 2u;
    par_cfg.install_crash_handler = false;

    auto app_res = App::Create(par_cfg);
    REQUIRE(app_res.has_value());
    App &app = *app_res;

    CHECK(app.WorkerThreads() == 2u);
    CHECK(app.ParallelEnabled());
    CHECK(jobsystem::GetWorkerCount() == 2u);

    std::atomic<u32> sim_runs{0u};
    std::atomic<u32> render_runs{0u};
    REQUIRE(app.MainSchedule().AddStage("Sim").has_value());
    const std::array<std::string_view, 1> after_sim{"Sim"};
    REQUIRE(app.MainSchedule().AddStage("Render", {}, after_sim, StageCadence::Render).has_value());

    REQUIRE(app.MainSchedule()
                .AddSystem(
                    "Sim", "Sys1",
                    [&](App &) -> VoidResult {
                      sim_runs.fetch_add(1u, std::memory_order_relaxed);
                      return {};
                    },
                    true)
                .has_value());
    REQUIRE(app.MainSchedule()
                .AddSystem(
                    "Sim", "Sys2",
                    [&](App &) -> VoidResult {
                      sim_runs.fetch_add(1u, std::memory_order_relaxed);
                      return {};
                    },
                    true)
                .has_value());
    REQUIRE(app.MainSchedule()
                .AddSystem(
                    "Render", "Render1",
                    [&](App &) -> VoidResult {
                      render_runs.fetch_add(1u, std::memory_order_relaxed);
                      return {};
                    },
                    true)
                .has_value());
    REQUIRE(app.MainSchedule().Compile().has_value());

    REQUIRE(app.MainSchedule().Run(app, StageCadence::Fixed).has_value());
    CHECK(sim_runs.load(std::memory_order_acquire) == 2u);
    CHECK(render_runs.load(std::memory_order_acquire) == 0u);

    REQUIRE(app.MainSchedule().Run(app, StageCadence::Render).has_value());
    CHECK(sim_runs.load(std::memory_order_acquire) == 2u);
    CHECK(render_runs.load(std::memory_order_acquire) == 1u);

    CHECK(app.Shutdown().has_value());
    CHECK(jobsystem::GetWorkerCount() == 0u);
  }
}

TEST_CASE("JobSystem shutdown runs jobs that are still queued") {
  const JobSystemRestoreGuard restore;
  REQUIRE(jobsystem::Initialize(1));
  std::atomic<bool> started{false};
  std::atomic<bool> release{false};
  std::atomic<u32> ran{0};
  jobsystem::Counter blocker;
  blocker.Submit([&](const jobsystem::JobArgs &) {
    started.store(true);
    while (!release.load())
      std::this_thread::yield();
  });
  while (!started.load())
    std::this_thread::yield();

  /* The only worker is held, so these stay queued until Shutdown() has asked it to stop. */
  jobsystem::Counter queued;
  queued.Dispatch(64, 1, [&](const jobsystem::JobArgs &) { ran.fetch_add(1); });
  std::thread releaser([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    release.store(true);
  });
  jobsystem::Shutdown();
  releaser.join();

  CHECK(ran.load() == 64u);
  CHECK(queued.PendingCount() == 0u);
}

TEST_CASE("ParallelFor treats a group_size of 0 as 1") {
  std::array<std::atomic<u32>, 8> hits{};
  jobsystem::ParallelFor(0u, 8u, 0u, [&](u32 i) { hits[i].fetch_add(1); });
  for (const auto &hit : hits)
    CHECK(hit.load() == 1u);
}

TEST_CASE("JobSystem handles submissions from short-lived external threads") {
  const JobSystemRestoreGuard restore;
  REQUIRE(jobsystem::Initialize(2));
  std::atomic<u32> ran{0u};
  std::vector<std::thread> threads;
  for (int t = 0; t < 8; ++t) {
    threads.emplace_back([&] {
      jobsystem::Counter c;
      for (int i = 0; i < 4; ++i)
        c.Submit([&](const jobsystem::JobArgs &) { ran.fetch_add(1u, std::memory_order_relaxed); });
      c.Wait();
    });
  }
  for (auto &th : threads)
    th.join();
  CHECK(ran.load() == 32u);
}

TEST_CASE("JobSystem invalidates thread-local worker index and stats across epochs") {
  const JobSystemRestoreGuard restore;
  REQUIRE(jobsystem::Initialize(2u));
  CHECK(jobsystem::GetCurrentWorkerIndex() == 2u);

  /* Populate main-thread queue/stats TLS, then shut down from another thread
     so this thread retains stale TLS pointers from the previous epoch. */
  {
    jobsystem::Counter warmup;
    warmup.Submit([](const jobsystem::JobArgs &) {});
    warmup.Wait();
  }

  std::thread other([&] { jobsystem::Shutdown(); });
  other.join();

  CHECK(jobsystem::GetCurrentWorkerIndex() == U32_MAX);

  /* Re-initialize from a different thread and submit from this thread so
     EnqueueJob() hits the overflow lane and calls IncOwnStat() with stale TLS. */
  std::thread reinit([&] { REQUIRE(jobsystem::Initialize(2u)); });
  reinit.join();

  CHECK(jobsystem::GetCurrentWorkerIndex() == U32_MAX);

  std::atomic<u32> executed{0u};
  jobsystem::Counter ctr;
  for (u32 i = 0u; i < 32u; ++i) {
    ctr.Submit([&](const jobsystem::JobArgs &args) {
      CHECK(args.worker_thread != U32_MAX);
      executed.fetch_add(1u, std::memory_order_relaxed);
    });
  }
  ctr.Wait();
  CHECK(executed.load() == 32u);

  jobsystem::Shutdown();
  CHECK(jobsystem::GetCurrentWorkerIndex() == U32_MAX);
}

TEST_CASE("JobSystem Counter::Wait races safely with concurrent Shutdown") {
  const JobSystemRestoreGuard restore;

  for (u32 iter = 0u; iter < 16u; ++iter) {
    REQUIRE(jobsystem::Initialize(2u));

    std::atomic<u32> ran{0u};
    std::atomic<bool> start_shutdown{false};
    jobsystem::Counter ctr;
    ctr.Dispatch(64u, 1u, [&](const jobsystem::JobArgs &a) {
      if (a.group_id == 0u) {
        start_shutdown.store(true, std::memory_order_release);
      }
      if ((a.group_id % 16u) == 0u) {
        jobsystem::Counter nested;
        nested.Submit(
            [&](const jobsystem::JobArgs &) { ran.fetch_add(1u, std::memory_order_relaxed); });
        nested.Wait();
      }
      ran.fetch_add(1u, std::memory_order_relaxed);
    });

    std::thread stopper([&] {
      while (!start_shutdown.load(std::memory_order_acquire))
        std::this_thread::yield();
      jobsystem::Shutdown();
    });

    ctr.Wait();
    stopper.join();

    CHECK(ctr.PendingCount() == 0u);
    CHECK(ran.load() == 68u);
  }

  /* Verify a 1-worker nested Counter::Wait does not deadlock when another
     thread initiates Shutdown() while the sole worker is waiting. */
  REQUIRE(jobsystem::Initialize(1u));
  std::atomic<bool> in_nested_wait{false};
  std::atomic<u32> nested_done{0u};
  jobsystem::Counter outer;
  outer.Submit([&](const jobsystem::JobArgs &) {
    jobsystem::Counter nested;
    nested.Dispatch(8u, 1u, [&](const jobsystem::JobArgs &) {
      nested_done.fetch_add(1u, std::memory_order_relaxed);
    });
    in_nested_wait.store(true, std::memory_order_release);
    nested.Wait();
  });

  std::thread stopper([&] {
    while (!in_nested_wait.load(std::memory_order_acquire))
      std::this_thread::yield();
    jobsystem::Shutdown();
  });

  outer.Wait();
  stopper.join();
  CHECK(nested_done.load() == 8u);
  CHECK(outer.PendingCount() == 0u);
}
