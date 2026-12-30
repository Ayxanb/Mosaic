#include <doctest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <mosaic/base/reflect.hpp>
#include <mosaic/base/type_id.hpp>
#include <mosaic/core/frame_allocator.hpp>
#include <mosaic/core/jobsystem.hpp>
#include <mosaic/core/vm_arena.hpp>
#include <mosaic/ecs/command_buffer.hpp>
#include <mosaic/ecs/detail/entity_pool.hpp>
#include <mosaic/ecs/resource_context.hpp>
#include <mosaic/ecs/system_scheduler.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/platform/events.hpp>
#include <mosaic/platform/process.hpp>

using namespace mosaic;

/* MOSAIC_REFLECT_BEGIN and MOSAIC_REFLECT_ENUM on custom types inside a user namespace
   must compile cleanly under GCC 12.2 -Werror. */
namespace core_hardening_ns {

enum class Mode : u8 { Idle = 0, Active = 3, Fault = 7 };

struct Payload {
  u32 id = 0;
  f32 scale = 1.0f;
  Mode mode = Mode::Idle;
};

} /* namespace core_hardening_ns */

MOSAIC_REFLECT_ENUM(::core_hardening_ns::Mode, Idle, Active, Fault)

MOSAIC_REFLECT_BEGIN(::core_hardening_ns::Payload)
MOSAIC_REFLECT_FIELD(id)
MOSAIC_REFLECT_FIELD(scale)
MOSAIC_REFLECT_FIELD(mode)
MOSAIC_REFLECT_END()

namespace {

/* test_component_registry.cpp has private types of the same names and other layouts. */
struct SameNameState {
  f64 values[8] = {1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0};
};
struct SameNameBadge {
  static constexpr ecs::StorageMode kStorageMode = ecs::StorageMode::Sparse;
  f64 values[4] = {1.0, 2.0, 3.0, 4.0};
};

} /* namespace */

namespace core_hardening_ns {

/* Used by test_component_registry.cpp. */
u32 OtherStateId() { return ecs::ComponentIdFor<SameNameState>(); }
TypeId OtherStateType() { return TypeIdOf<SameNameState>(); }
u32 OtherStateEvent() { return events::detail::EventTypeID<SameNameState>(); }
void AddOtherState(ecs::World &world, ecs::Entity entity) {
  world.Add<SameNameState>(entity);
  world.Add<SameNameBadge>(entity);
}

} /* namespace core_hardening_ns */

namespace {

struct HardeningArchA {
  u32 value = 11u;
};

struct HardeningArchB {
  std::string label = "default";
};

struct HardeningSparseC {
  static constexpr ecs::StorageMode kStorageMode = ecs::StorageMode::Sparse;
  i32 tag = -7;
};

struct JobSystemRestoreGuard {
  ~JobSystemRestoreGuard() {
    jobsystem::Shutdown();
    (void)jobsystem::Initialize();
  }
};

} /* namespace */

/* Overflow safety in FrameAllocator::AllocSpan and VmLinearArena */
TEST_CASE("Core hardening: FrameAllocator::AllocSpan overflow returns "
          "empty span") {
  FrameAllocator fa;
  fa.BeginFrame(0);

  const auto overflow_span = fa.AllocSpan<u64>(SIZE_MAX / 4);
  CHECK(overflow_span.empty());

  /* Subsequent normal allocation still works cleanly. */
  fa.BeginFrame(1);
  const auto ok = fa.AllocSpan<u32>(32);
  REQUIRE(ok.size() == 32);
  ok[0] = 0x12345678u;
  ok[31] = 0x87654321u;
  CHECK(ok[0] == 0x12345678u);
  CHECK(ok[31] == 0x87654321u);
}

TEST_CASE("Core hardening: VmLinearArena overflow on Init/Alloc "
          "preserves offset") {
  core::VmLinearArena bad_arena;
  CHECK_FALSE(bad_arena.Init(std::numeric_limits<u64>::max()));
  CHECK_FALSE(bad_arena.IsValid());
  CHECK(bad_arena.UsedBytes() == 0u);

  core::VmLinearArena arena;
  REQUIRE(arena.Init(64u * 1024u));
  void *first = arena.Alloc(128u, 16u);
  REQUIRE(first != nullptr);
  const u64 used_before = arena.UsedBytes();
  CHECK(used_before >= 128u);

  /* Overflowing byte counts and out-of-capacity requests must fail without
   * corrupting offset. */
  CHECK(arena.Alloc(std::numeric_limits<u64>::max(), 16u) == nullptr);
  CHECK(arena.UsedBytes() == used_before);
  CHECK(arena.Alloc(std::numeric_limits<u64>::max() - 8u, 16u) == nullptr);
  CHECK(arena.UsedBytes() == used_before);
  CHECK(arena.Alloc(128u * 1024u, 16u) == nullptr);
  CHECK(arena.UsedBytes() == used_before);

  CHECK(arena.AllocConcurrent(std::numeric_limits<u64>::max() - 8u, 16u) == nullptr);
  CHECK(arena.UsedBytes() == used_before);

  /* Valid follow-up allocation still succeeds. */
  void *second = arena.Alloc(64u, 16u);
  REQUIRE(second != nullptr);
  CHECK(arena.UsedBytes() >= used_before + 64u);
}

/* User-namespace reflection macros */
TEST_CASE("Core hardening: MOSAIC_REFLECT_BEGIN and MOSAIC_REFLECT_ENUM work in "
          "user namespace") {
  using core_hardening_ns::Mode;
  using core_hardening_ns::Payload;

  static_assert(mosaic::kHasReflect<Payload>);
  static_assert(mosaic::EnumReflect<Mode>::reflected);

  CHECK(std::string_view(mosaic::EnumName(Mode::Idle)) == "Idle");
  CHECK(std::string_view(mosaic::EnumName(Mode::Active)) == "Active");
  CHECK(std::string_view(mosaic::EnumName(Mode::Fault)) == "Fault");

  Mode parsed = Mode::Idle;
  CHECK(mosaic::EnumValue("Fault", parsed));
  CHECK(parsed == Mode::Fault);

  Payload p{.id = 77u, .scale = 2.5f, .mode = Mode::Active};
  std::vector<std::string> visited;
  mosaic::Reflect<Payload>::ForEachField(
      p, [&](const char *field_name, const auto &, mosaic::FieldHint) {
        visited.emplace_back(field_name);
      });
  REQUIRE(visited.size() == 3u);
  CHECK(visited[0] == "id");
  CHECK(visited[1] == "scale");
  CHECK(visited[2] == "mode");
}

/* EntityPool Create/Destroy/Clear round-trip stress test */
TEST_CASE("Core hardening: EntityPool Create/Destroy/Clear round-trip "
          "stress") {
  ecs::EntityPool pool;
  std::vector<ecs::Entity> stale_handles;

  for (u32 round = 0; round < 8u; ++round) {
    const u32 n = (round == 0u) ? 1u : (64u * round);
    std::vector<ecs::Entity> live;
    live.reserve(n);
    for (u32 i = 0; i < n; ++i) {
      const ecs::Entity e = pool.Create();
      REQUIRE(e.IsValid());
      CHECK(pool.IsValid(e));
      CHECK(pool.At(e.index) == e);
      live.push_back(e);
    }
    CHECK(pool.Count() == n);

    /* Destroy every even-indexed entity and verify invalidation. */
    std::vector<ecs::Entity> surviving;
    surviving.reserve(n);
    for (u32 i = 0; i < n; ++i) {
      if ((i & 1u) == 0u) {
        pool.Destroy(live[i]);
        CHECK_FALSE(pool.IsValid(live[i]));
        CHECK(pool.At(live[i].index) == ecs::InvalidEntity);
        stale_handles.push_back(live[i]);
      } else {
        surviving.push_back(live[i]);
      }
    }
    CHECK(pool.Count() == surviving.size());
    for (const ecs::Entity e : surviving) {
      CHECK(pool.IsValid(e));
      CHECK(pool.At(e.index) == e);
    }

    /* Re-create destroyed slots and verify recycled handles bump version. */
    const u32 recreate_count = static_cast<u32>(n - surviving.size());
    for (u32 i = 0; i < recreate_count; ++i) {
      const ecs::Entity e = pool.Create();
      CHECK(pool.IsValid(e));
      CHECK(pool.At(e.index) == e);
      surviving.push_back(e);
    }
    CHECK(pool.Count() == n);

    /* Double-destroy on an already-stale handle must be a safe no-op. */
    for (const ecs::Entity stale : stale_handles) {
      CHECK_FALSE(pool.IsValid(stale));
      pool.Destroy(stale);
    }
    CHECK(pool.Count() == n);

    /* Clear invalidates every live handle while keeping the pool reusable. */
    pool.Clear();
    CHECK(pool.Count() == 0u);
    CHECK(pool.Entities().empty());
    for (const ecs::Entity e : surviving) {
      CHECK_FALSE(pool.IsValid(e));
      CHECK(pool.At(e.index) == ecs::InvalidEntity);
      stale_handles.push_back(e);
    }
  }
}

/* SystemScheduler rejects a 3-node cycle (A -> B -> C -> A),
   returns an error naming the cycle, and executes 0 systems. */
TEST_CASE("Core hardening: SystemScheduler rejects 3-node cycle and "
          "runs 0 systems") {
  ecs::SystemScheduler sched;
  std::atomic<u32> executed{0u};

  struct CycleSystem final : ecs::System {
    std::string_view name;
    std::string_view before_target;
    std::atomic<u32> &counter;

    CycleSystem(std::string_view n, std::string_view b, std::atomic<u32> &c)
        : name(n), before_target(b), counter(c) {}

    ecs::SystemDescription Describe() const override {
      return {.name = name,
              .phase = ecs::SystemPhase::Update,
              .domain = ecs::SystemDomain::Simulation,
              .before = {before_target}};
    }
    void Execute(ecs::SystemContext &) override {
      counter.fetch_add(1u, std::memory_order_relaxed);
    }
  };

  REQUIRE(sched.Register(std::make_unique<CycleSystem>("CycleA", "CycleB", executed)).has_value());
  REQUIRE(sched.Register(std::make_unique<CycleSystem>("CycleB", "CycleC", executed)).has_value());
  REQUIRE(sched.Register(std::make_unique<CycleSystem>("CycleC", "CycleA", executed)).has_value());

  const auto built = sched.Build();
  REQUIRE_FALSE(built.has_value());
  const std::string &err = built.error().message;
  CHECK_FALSE(err.empty());
  const bool names_cycle = err.find("CycleA") != std::string::npos ||
                           err.find("CycleB") != std::string::npos ||
                           err.find("CycleC") != std::string::npos;
  CHECK(names_cycle);

  ecs::World world;
  ecs::CommandBuffer commands;
  ecs::ResourceContext resources;
  ecs::SystemContext ctx{&world, commands, resources, 0.016f, 0.016f, 0};
  CHECK_FALSE(sched.Run(ecs::SystemDomain::Simulation, ecs::SystemPhase::Update, ctx).has_value());
  CHECK(executed.load(std::memory_order_acquire) == 0u);
}

/* Counter inline execution when uninitialized; Async execution on worker pool */
TEST_CASE("Core hardening: Counter runs inline when uninitialized and Async "
          "runs on worker pool") {
  const JobSystemRestoreGuard restore;

  /* Shut down the job system and verify Counter runs inline without
   * deadlocking. */
  jobsystem::Shutdown();
  REQUIRE(jobsystem::GetWorkerCount() == 0u);

  std::atomic<u32> inline_ran{0u};
  jobsystem::Counter ctr;
  for (u32 i = 0; i < 16u; ++i)
    ctr.Submit([&inline_ran](const jobsystem::JobArgs &) {
      inline_ran.fetch_add(1u, std::memory_order_relaxed);
    });
  ctr.Dispatch(32u, 4u, [&inline_ran](const jobsystem::JobArgs &) {
    inline_ran.fetch_add(1u, std::memory_order_relaxed);
  });
  ctr.Wait();
  CHECK(inline_ran.load(std::memory_order_acquire) == 48u);
  CHECK_FALSE(ctr.IsBusy());

  /* Initialize pool and verify jobsystem::Async runs on pool workers. */
  REQUIRE(jobsystem::Initialize(2u));
  REQUIRE(jobsystem::GetWorkerCount() == 2u);

  std::atomic<u32> pool_hits{0u};
#if defined(__cpp_exceptions)
  std::vector<std::future<u32>> futures;
  futures.reserve(16u);
  for (u32 i = 0; i < 16u; ++i) {
    futures.push_back(jobsystem::Async([i, &pool_hits]() -> u32 {
      if (jobsystem::GetCurrentWorkerIndex() != U32_MAX)
        pool_hits.fetch_add(1u, std::memory_order_relaxed);
      return i * 3u + 1u;
    }));
  }

  for (u32 i = 0; i < 16u; ++i)
    CHECK(futures[i].get() == i * 3u + 1u);
#else
  std::array<u32, 16u> results{};
  jobsystem::Counter pool_ctr;
  for (u32 i = 0; i < 16u; ++i) {
    pool_ctr.Submit([i, &pool_hits, &results](const jobsystem::JobArgs &) {
      if (jobsystem::GetCurrentWorkerIndex() != U32_MAX)
        pool_hits.fetch_add(1u, std::memory_order_relaxed);
      results[i] = i * 3u + 1u;
    });
  }
  pool_ctr.Wait();
  for (u32 i = 0; i < 16u; ++i)
    CHECK(results[i] == i * 3u + 1u);
#endif
  CHECK(pool_hits.load(std::memory_order_acquire) > 0u);
}

/* World::CreateWith spawns entities cleanly without shared_ptr overhead */
TEST_CASE("Core hardening: World::CreateWith spawns archetype and "
          "sparse components") {
  ecs::World world;

  /* Variadic CreateWith overload */
  const ecs::Entity e1 =
      world.CreateWith(HardeningArchA{42u}, HardeningArchB{"alpha"}, HardeningSparseC{99});
  REQUIRE(world.IsValid(e1));
  REQUIRE(world.Has<HardeningArchA>(e1));
  REQUIRE(world.Has<HardeningArchB>(e1));
  REQUIRE(world.Has<HardeningSparseC>(e1));
  CHECK(world.Get<HardeningArchA>(e1).value == 42u);
  CHECK(world.Get<HardeningArchB>(e1).label == "alpha");
  CHECK(world.Get<HardeningSparseC>(e1).tag == 99);

  /* DefaultComponent span CreateWith overload */
  std::array<ecs::World::DefaultComponent, 3> descs = {
      ecs::World::DescribeDefaultComponent<HardeningArchA>(),
      ecs::World::DescribeDefaultComponent<HardeningArchB>(),
      ecs::World::DescribeDefaultComponent<HardeningSparseC>(),
  };
  std::sort(descs.begin(), descs.end(),
            [](const ecs::World::DefaultComponent &a, const ecs::World::DefaultComponent &b) {
              return a.id < b.id;
            });

  std::vector<ecs::Entity> spawned;
  spawned.reserve(64u);
  for (u32 i = 0; i < 64u; ++i) {
    const ecs::Entity e = world.CreateWith(descs);
    REQUIRE(world.IsValid(e));
    CHECK(world.Get<HardeningArchA>(e).value == 11u);
    CHECK(world.Get<HardeningArchB>(e).label == "default");
    CHECK(world.Get<HardeningSparseC>(e).tag == -7);
    spawned.push_back(e);
  }
  CHECK(world.EntityCount() == 65u);
  CHECK(world.ComponentCount<HardeningArchA>() == 65u);
  CHECK(world.ComponentCount<HardeningArchB>() == 65u);
  CHECK(world.ComponentCount<HardeningSparseC>() == 65u);

  for (const ecs::Entity e : spawned)
    world.Destroy(e);
  CHECK(world.EntityCount() == 1u);
  CHECK(world.IsValid(e1));
}

/* Aborts by design, so it is skipped here and runs in a child process of the case below. */
TEST_CASE("ECS hardening child: a component id reused with another layout" * doctest::skip()) {
  ecs::detail::ArchetypeStorage storage;
  storage.EnsureTypeInfo<HardeningArchA>(3u);
  storage.EnsureTypeInfo<SameNameState>(3u);
}

TEST_CASE("ECS hardening child: a sparse component id reused with another layout" *
          doctest::skip()) {
  ecs::ComponentStorage storage;
  (void)storage.GetOrCreate<HardeningSparseC>(3u);
  (void)storage.GetOrCreate<SameNameBadge>(3u);
}

TEST_CASE("ECS hardening: a component id reused with another layout is fatal") {
  for (const char *name :
       {"ECS hardening child: a component id reused with another layout",
        "ECS hardening child: a sparse component id reused with another layout"}) {
    CAPTURE(name);
    auto child =
        platform::Process::Start({.program = platform::GetExecutablePath(),
                                  .args = {std::string("--test-case=") + name, "--no-skip"},
                                  .capture_output = true});
    REQUIRE(child.has_value());
    CHECK(child->Wait() != 0);
    const std::string output = child->ReadOutput();
    CHECK_MESSAGE(output.find("Two component types share an id") != std::string::npos, output);
  }
}
