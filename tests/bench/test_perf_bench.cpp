#include <doctest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>
#include <type_traits>
#include <vector>

#include <mosaic/core/jobsystem.hpp>
#include <mosaic/ecs/command_buffer.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/resource_context.hpp>
#include <mosaic/ecs/resource_id.hpp>
#include <mosaic/ecs/system_scheduler.hpp>
#include <mosaic/scene/scene.hpp>
#include <mosaic/serialize/type_registry.hpp>
#include <mosaic/serialize/world_serializer.hpp>

using namespace mosaic;
using Clock = std::chrono::steady_clock;

/* Performance validation: reports (never asserts) the core scaling numbers -
   ECS iteration, scheduler build/run overhead, command-buffer throughput, and
   ResourceContext lookup cost - at 1/2/4/8/hardware workers. The jobsystem is
   re-initialized per config and restored to the hardware default afterwards.
   Rendering-side numbers (extraction speedup, RenderGraph compile, pass
   recording) come from the runtime stats.csv under the smoke runs. */

namespace {

f64 Ms(const Clock::time_point &a, const Clock::time_point &b) {
  return std::chrono::duration<f64, std::milli>(b - a).count();
}

struct BenchComponent {
  glm::vec4 v{};
  f32 w = 1.0f;
};

struct BenchSparseComponent {
  static constexpr ecs::StorageMode kStorageMode = ecs::StorageMode::Sparse;
  glm::vec4 v{};
  f32 w = 1.0f;
};

u64 SumView(ecs::World &world) {
  u64 acc = 0;
  for (auto [e, c] : world.View<const BenchComponent>()) {
    (void)e;
    acc += static_cast<u64>(c.w);
  }
  return acc;
}

u64 SumTable(ecs::World &world) {
  u64 acc = 0;
  world.View<const BenchComponent>().ForEachTable(
      [&](std::span<const ecs::Entity>, std::span<const BenchComponent> cs) {
        for (const BenchComponent &c : cs)
          acc += static_cast<u64>(c.w);
      });
  return acc;
}

u64 SumParallel(ecs::World &world) {
  const u32 steps = jobsystem::GetWorkerCount() + 1;
  u64 acc = 0;
  std::vector<std::atomic<u64>> partials(steps);
  world.View<const BenchComponent>().ForEachParallel([&](ecs::Entity, const BenchComponent &c) {
    const u32 slot = jobsystem::GetCurrentWorkerIndex() == U32_MAX
                         ? steps - 1
                         : jobsystem::GetCurrentWorkerIndex();
    partials[slot].fetch_add(static_cast<u64>(c.w), std::memory_order_relaxed);
  });
  for (auto &p : partials)
    acc += p.load(std::memory_order_relaxed);
  return acc;
}

u64 SumSparse(ecs::World &world) {
  u64 acc = 0;
  for (auto [e, c] : world.View<const BenchSparseComponent>()) {
    (void)e;
    acc += static_cast<u64>(c.w);
  }
  return acc;
}

u64 RunConfig(u32 workers) {
  jobsystem::Shutdown();
  REQUIRE(jobsystem::Initialize(workers));
  const u32 active_workers = jobsystem::GetWorkerCount();
  if (workers != 0)
    CHECK(active_workers == workers);

  constexpr u32 kEntities = 200'000;

  /* ECS iteration: Archetype View vs ForEachTable vs ForEachParallel vs
   * SparseSet, 8 passes. */
  ecs::World world;
  for (u32 i = 0; i < kEntities; ++i)
    (void)world.CreateWith(BenchComponent{}, BenchSparseComponent{});
  volatile u64 checksum_sink = 0;
  u64 check = 0;
  for (u32 pass = 0; pass < 8; ++pass) {
    const auto t0 = Clock::now();
    const u64 s_view = SumView(world);
    const f64 serial_ms = Ms(t0, Clock::now());
    const auto t1 = Clock::now();
    const u64 s_table = SumTable(world);
    const f64 table_ms = Ms(t1, Clock::now());
    const auto t2 = Clock::now();
    const u64 s_par = SumParallel(world);
    const f64 par_ms = Ms(t2, Clock::now());
    const auto t3 = Clock::now();
    const u64 s_sparse = SumSparse(world);
    const f64 sparse_ms = Ms(t3, Clock::now());
    check = s_view;
    checksum_sink = s_view + s_table + s_par + s_sparse;
    if (pass == 7) {
      CHECK(s_view == kEntities);
      CHECK(s_table == kEntities);
      CHECK(s_par == kEntities);
      CHECK(s_sparse == kEntities);
      std::printf("[perf] iter(%u workers): arch_view %.3f ms  arch_table %.3f "
                  "ms  arch_par %.3f ms  "
                  "sparse %.3f ms  (sum %llu)\n",
                  active_workers, serial_ms, table_ms, par_ms, sparse_ms,
                  static_cast<unsigned long long>(check));
    }
  }

  /* Scheduler build + run overhead: 32 trivial systems (unique names - the
     scheduler rejects duplicates at Register). */
  ecs::SystemScheduler sched;
  for (u32 i = 0; i < 32; ++i) {
    struct Trivial final : ecs::System {
      std::string name;
      explicit Trivial(u32 n) : name("trivial_" + std::to_string(n)) {}
      ecs::SystemDescription Describe() const override {
        return {.name = name, .phase = ecs::SystemPhase::Update};
      }
      void Execute(ecs::SystemContext &) override {}
    };
    REQUIRE(sched.Register(std::make_unique<Trivial>(i)).has_value());
  }
  const auto t0 = Clock::now();
  const auto build_sched = [](auto &s) {
    if constexpr (std::is_void_v<decltype(s.Build())>) {
      s.Build();
    } else {
      REQUIRE(s.Build().has_value());
    }
  };
  build_sched(sched);
  const f64 build_ms = Ms(t0, Clock::now());
  ecs::CommandBuffer commands;
  ecs::ResourceContext resources;
  ecs::SystemContext ctx{&world, commands, resources, 0.016f, 0.016f, 0};
  const auto t1 = Clock::now();
  const VoidResult ran = sched.Run(ecs::SystemDomain::Simulation, ecs::SystemPhase::Update, ctx);
  const f64 run_ms = Ms(t1, Clock::now());
  REQUIRE(ran.has_value());
  std::printf("[perf] scheduler(%u workers): build %.3f ms  run(32 empty "
              "systems) %.3f ms\n",
              active_workers, build_ms, run_ms);

  /* Command-buffer throughput: 200k deferred adds + flush. */
  const auto t2 = Clock::now();
  for (u32 i = 0; i < kEntities; ++i)
    commands.Add<BenchComponent>(world.EntityAt(i), BenchComponent{});
  const f64 append_ms = Ms(t2, Clock::now());
  const auto t3 = Clock::now();
  commands.Flush(world);
  const f64 flush_ms = Ms(t3, Clock::now());
  std::printf("[perf] commands(%u workers): %u appends %.3f ms  flush %.3f ms\n", active_workers,
              kEntities, append_ms, flush_ms);

  /* ResourceContext lookup: 1M TryGet calls on a frozen registry. */
  struct Cap {};
  resources.Set<Cap>(nullptr);
  volatile void *sink = nullptr;
  const auto t4 = Clock::now();
  for (u32 i = 0; i < 1'000'000; ++i)
    sink = resources.TryGet<Cap>();
  std::printf("[perf] ResourceContext(%u workers): 1M TryGet %.3f ms\n", active_workers,
              Ms(t4, Clock::now()));
  (void)sink;

  return checksum_sink;
}

} /* namespace */

TEST_CASE("perf: engine-wide scaling report (report-only)") {
  u64 total_checksum = 0;
  total_checksum += RunConfig(1);
  total_checksum += RunConfig(2);
  total_checksum += RunConfig(4);
  total_checksum += RunConfig(8); /* validate at a fixed 8 workers too */
  total_checksum += RunConfig(0); /* hardware default */
  volatile u64 sink = total_checksum;
  CHECK(sink != 0);
}

/* The number behind the MOSW format: a world save against the same entities as scene JSON. */
TEST_CASE("perf: world blob against scene JSON (report-only)") {
  constexpr u32 kEntities = 20'000;
  constexpr u32 kRounds = 5;
  const serialize::TypeRegistry types;
  ecs::World world;
  std::vector<ecs::Entity> entities;
  for (u32 i = 0; i < kEntities; ++i) {
    const f32 x = static_cast<f32>(i) * 0.37f;
    ecs::NameComponent name;
    name.Set("entity_" + std::to_string(i));
    entities.push_back(world.CreateWith(ecs::TransformComponent{.position = {x, 1.5f, -x}}, name));
  }

  f64 best[4] = {1e9, 1e9, 1e9, 1e9};
  std::vector<u8> blob;
  std::string text;
  for (u32 round = 0; round < kRounds; ++round) {
    const auto t0 = Clock::now();
    serialize::SaveWorldToBlob(world, types, blob);
    const auto t1 = Clock::now();
    const auto json = scene::SerializeScene(world, entities, types);
    REQUIRE(json.has_value());
    text = json->Dump();
    const auto t2 = Clock::now();
    ecs::World from_blob;
    REQUIRE(serialize::LoadWorldFromBlob(from_blob, types, blob).has_value());
    const auto t3 = Clock::now();
    ecs::World from_json;
    REQUIRE(scene::InstantiateSceneFromJsonText(from_json, text, types).has_value());
    const auto t4 = Clock::now();
    CHECK(from_blob.EntityCount() == kEntities);
    CHECK(from_json.EntityCount() == kEntities);
    const f64 ms[4] = {Ms(t0, t1), Ms(t1, t2), Ms(t2, t3), Ms(t3, t4)};
    for (u32 i = 0; i < 4; ++i)
      best[i] = std::min(best[i], ms[i]);
  }
  std::printf("[perf] world of %u entities: blob %zu bytes, save %.2f ms, load %.2f ms; "
              "scene JSON %zu bytes, save %.2f ms, load %.2f ms\n",
              kEntities, blob.size(), best[0], best[2], text.size(), best[1], best[3]);
}
