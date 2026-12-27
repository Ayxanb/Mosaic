#include <doctest.h>

#include <mosaic/core/frame_allocator.hpp>
#include <mosaic/core/jobsystem.hpp>
#include <mosaic/ecs/command_buffer.hpp>
#include <mosaic/ecs/world.hpp>

#include <array>
#include <atomic>
#include <cstdint>
#include <string_view>
#include <thread>
#include <vector>

using namespace mosaic;

namespace {

struct QA {
  int value = 0;
};
struct QB {
  int tag = 0;
};

} /* namespace */

/* Data-parallel query execution: workers walk disjoint ranges of the
   base set, so every match is visited exactly once and non-matches are skipped
   - including the inline (adaptive) path for sets below the threshold. */
TEST_CASE("ecs::Query::ForEachParallel visits each match exactly once (inline)") {
  REQUIRE(jobsystem::Initialize(2));

  ecs::World world;
  constexpr u32 kCount = 2048;
  std::array<ecs::Entity, kCount> entities;
  for (u32 i = 0; i < kCount; ++i) {
    entities[i] = world.Create();
    world.Add<QA>(entities[i], QA{.value = static_cast<int>(i)});
  }
  /* Even indices carry QB too, so the base set is the QB set and half the
     base walk must filter on QA membership. */
  for (u32 i = 0; i < kCount; i += 2)
    world.Add<QB>(entities[i], QB{.tag = 1});

  CHECK(world.View<QA>().EntityCount() == kCount);

  std::array<std::atomic<int>, kCount> seen{};
  for (auto &s : seen)
    s.store(0);

  world.View<QA, QB>().ForEachParallel([&seen](ecs::Entity entity, QA &a, QB &) {
    seen[entity.index].fetch_add(1, std::memory_order_relaxed);
    ++a.value;
  });

  unsigned visited = 0;
  for (u32 i = 0; i < kCount; ++i) {
    if (i % 2 == 0) {
      CHECK(seen[i].load() == 1);
      ++visited;
    } else {
      CHECK(seen[i].load() == 0);
    }
  }
  CHECK(visited == kCount / 2);
  CHECK(world.Get<QA>(entities[0]).value == 1); /* the fn ran and mutated data */
}

TEST_CASE("ecs::Query::ForEachParallel dispatches parallel chunks") {
  REQUIRE(jobsystem::Initialize(4));

  ecs::World world;
  constexpr u32 kCount = 5000; /* > the 4096 adaptive cutoff -> job dispatch */
  std::vector<ecs::Entity> entities;
  entities.reserve(kCount);
  for (u32 i = 0; i < kCount; ++i) {
    entities.push_back(world.Create());
    world.Add<QA>(entities.back());
    world.Add<QB>(entities.back());
  }

  std::atomic<int> matches{0};
  world.View<QA, QB>().ForEachParallel(
      [&matches](ecs::Entity, QA &, QB &) { matches.fetch_add(1, std::memory_order_relaxed); });
  CHECK(matches.load() == static_cast<int>(kCount));
}

TEST_CASE("ecs::Query::ForEachParallel handles an empty and a single-entity set") {
  REQUIRE(jobsystem::Initialize(2));

  ecs::World world;
  world.View<QA>().ForEachParallel([](ecs::Entity, QA &) { /* no entities -> no-op */ });

  const auto e = world.Create();
  world.Add<QA>(e, QA{.value = 9});
  int visits = 0;
  world.View<QA>().ForEachParallel([&visits](ecs::Entity, QA &a) {
    ++visits;
    CHECK(a.value == 9);
  });
  CHECK(visits == 1);
}

/* Worker-local temporary arenas: a worker bumps only its own arena,
   the frame boundary rewinds it, and non-worker threads fall back to the
   shared allocator. */
TEST_CASE("WorkerFrameArena: per-worker bump arenas allocate and reset at "
          "frame boundaries") {
  REQUIRE(jobsystem::Initialize(2));

  WorkerFrameArena *arena = WorkerFrameArena::Get();
  REQUIRE(arena != nullptr); /* after Initialize the main thread holds a worker slot */

  ResetWorkerFrameArenas(0);
  auto *a = arena->Alloc(64, 8);
  REQUIRE(a != nullptr);
  auto *b = arena->Alloc(16, 4);
  REQUIRE(b != nullptr);
  CHECK(static_cast<const u8 *>(a) < static_cast<const u8 *>(b)); /* bump order */

  /* The frame boundary rewinds the active double-buffered slot. */
  ResetWorkerFrameArenas(0);
  auto *c = arena->Alloc(32, 8);
  REQUIRE(c != nullptr);
  CHECK(c == a);

  /* Alignment is honored on the rewound slot. */
  auto *d = arena->Alloc(1, 32);
  REQUIRE(d != nullptr);
  CHECK(reinterpret_cast<std::uintptr_t>(d) % 32 == 0);
}

TEST_CASE("WorkerFrameArena: non-worker threads get nullptr") {
  std::thread t([] { CHECK(WorkerFrameArena::Get() == nullptr); });
  t.join();
}

namespace {

struct ViolationRecorder {
  int count = 0;
  std::string_view last_op{};
};

void RecordViolation(const char *op, void *user_data) {
  auto *rec = static_cast<ViolationRecorder *>(user_data);
  ++rec->count;
  rec->last_op = op ? std::string_view(op) : std::string_view{};
}

} /* namespace */

TEST_CASE("ecs::Query structural-mutation guard detects mutations across iteration modes") {
  ecs::World world;
  ViolationRecorder rec;
  world.SetStructuralMutationViolationHandler(&RecordViolation, &rec);

  const auto e1 = world.Create();
  const auto e2 = world.Create();
  world.Add<QA>(e1, QA{.value = 10});
  world.Add<QA>(e2, QA{.value = 20});

  CHECK_FALSE(world.IsIteratingQueries());
  CHECK(world.ActiveQueryCount() == 0u);

  /* Range-for iteration: Create, Destroy, Add, Remove all trigger the guard. */
  for (auto [e, a] : world.View<QA>()) {
    CHECK(world.IsIteratingQueries());
    CHECK(world.ActiveQueryCount() == 1u);
    (void)a;
    (void)world.Create();
    CHECK(rec.count == 1);
    CHECK(rec.last_op == "World::Create");
    world.Add<QB>(e, QB{.tag = 1});
    CHECK(rec.count == 2);
    CHECK(rec.last_op == "World::Add");
    world.Remove<QB>(e);
    CHECK(rec.count == 3);
    CHECK(rec.last_op == "World::Remove");
    world.Destroy(e);
    CHECK(rec.count == 4);
    CHECK(rec.last_op == "World::Destroy");
    break;
  }
  /* Early break must release the RAII QueryGuard cleanly. */
  CHECK_FALSE(world.IsIteratingQueries());
  CHECK(world.ActiveQueryCount() == 0u);

  /* Query::Each guards active iteration and detects violations. */
  const auto e3 = world.Create();
  world.Add<QA>(e3, QA{.value = 30});
  int each_seen = 0;
  world.View<QA>().Each([&](ecs::Entity, QA &) {
    CHECK(world.IsIteratingQueries());
    ++each_seen;
    if (each_seen == 1) {
      (void)world.Create();
    }
  });
  CHECK(each_seen >= 1);
  CHECK(rec.count == 5);
  CHECK(rec.last_op == "World::Create");
  CHECK_FALSE(world.IsIteratingQueries());

  /* Query::ForEachTable and CachedQuery::View guard active iteration. */
  auto cached = world.MakeCachedQuery<const QA>();
  bool saw_table = false;
  cached.View(world.CurrentTick())
      .ForEachTable([&](std::span<const ecs::Entity>, std::span<const QA>) {
        CHECK(world.IsIteratingQueries());
        saw_table = true;
        (void)world.Create();
      });
  CHECK(saw_table);
  CHECK(rec.count == 6);
  CHECK_FALSE(world.IsIteratingQueries());

  /* Nested queries track depth accurately. */
  for (auto [outer_e, outer_a] : world.View<const QA>()) {
    (void)outer_e;
    (void)outer_a;
    CHECK(world.ActiveQueryCount() == 1u);
    for (auto [inner_e, inner_a] : world.View<const QA>()) {
      (void)inner_e;
      (void)inner_a;
      CHECK(world.ActiveQueryCount() == 2u);
      break;
    }
    CHECK(world.ActiveQueryCount() == 1u);
    break;
  }
  CHECK_FALSE(world.IsIteratingQueries());

  /* Deferred CommandBuffer mutations during iteration produce zero violations. */
  const int violations_before_deferred = rec.count;
  const u64 epoch_before = world.StructuralEpoch();
  ecs::CommandBuffer commands;
  world.View<QA>().Each([&](ecs::Entity e, QA &a) {
    CHECK(world.IsIteratingQueries());
    commands.Add<QB>(e, QB{.tag = a.value});
    commands.Create(QA{.value = a.value + 1});
  });
  CHECK_FALSE(world.IsIteratingQueries());
  CHECK(rec.count == violations_before_deferred);
  CHECK(world.StructuralEpoch() == epoch_before);

  commands.Flush(world);
  CHECK(rec.count == violations_before_deferred);
  CHECK(world.StructuralEpoch() > epoch_before);
  CHECK(world.ComponentCount<QB>() > 0u);

  world.SetStructuralMutationViolationHandler(nullptr);
}

TEST_CASE("ecs::CommandBuffer: cross-stream CreateDeferred with lower-stream Add/Set") {
  REQUIRE(jobsystem::Initialize(2));

  ecs::World world;
  ecs::CommandBuffer commands;

  /* Record CreateDeferred on the main thread (higher stream index than worker 0),
     then have worker 0 (stream 0) record Add<QB> and Set<QA> against that handle. */
  const ecs::DeferredEntity deferred = commands.CreateDeferred(QA{.value = 10});

  jobsystem::Counter counter = {};
  counter.Submit([&commands, deferred](const jobsystem::JobArgs &) {
    commands.Add<QB>(deferred, QB{.tag = 77});
    commands.Set<QA>(deferred, QA{.value = 42});
  });
  counter.Wait();

  commands.Flush(world);

  CHECK(world.EntityCount() == 1u);
  u32 visited = 0u;
  world.View<const QA, const QB>().Each([&](ecs::Entity, const QA &a, const QB &b) {
    CHECK(a.value == 42);
    CHECK(b.tag == 77);
    ++visited;
  });
  CHECK(visited == 1u);
}

TEST_CASE("ecs::detail::QueryProfileSession: non-worker U32_MAX uses atomic overflow without "
          "racing worker 0") {
  ecs::detail::QueryProfileSession session;

  std::thread worker0([&session]() {
    for (int i = 0; i < 1000; ++i)
      session.Add(0u, 0.25);
  });
  std::thread external1([&session]() {
    for (int i = 0; i < 1000; ++i)
      session.Add(U32_MAX, 0.5);
  });
  std::thread external2([&session]() {
    for (int i = 0; i < 1000; ++i)
      session.Add(U32_MAX, 0.75);
  });
  worker0.join();
  external1.join();
  external2.join();

  CHECK(session.slots[0].ms == doctest::Approx(250.0));
  CHECK(session.Sum() == doctest::Approx(1500.0));
}

TEST_CASE("ecs::Query::ForEachParallel: survives TLS parallel accumulator clobbering during Wait") {
  REQUIRE(jobsystem::Initialize(2));

  ecs::World world;
  constexpr u32 kCount = 5000u;
  for (u32 i = 0u; i < kCount; ++i) {
    const auto e = world.Create();
    world.Add<QA>(e, QA{.value = static_cast<int>(i)});
  }

  f64 outer_accum = 0.0;
  f64 *const prev = ecs::detail::CurrentNodeParallelAccum();
  ecs::detail::SetCurrentNodeParallelAccum(&outer_accum);

  std::atomic<u32> visited{0u};
  world.View<QA>().ForEachParallel([&visited](ecs::Entity, QA &) {
    /* Simulate a stolen peer system clearing thread-local accumulator mid-query. */
    ecs::detail::SetCurrentNodeParallelAccum(nullptr);
    visited.fetch_add(1u, std::memory_order_relaxed);
  });

  ecs::detail::SetCurrentNodeParallelAccum(prev);
  CHECK(visited.load() == kCount);
  CHECK(outer_accum >= 0.0);
}

TEST_CASE("ecs::detail: ParsePositiveU64 and ClampQueryChunkEntities edge values") {
  using ecs::detail::ClampQueryChunkEntities;
  using ecs::detail::ParsePositiveU64;

  CHECK(ParsePositiveU64(nullptr, 4096u) == 4096u);
  CHECK(ParsePositiveU64("", 4096u) == 4096u);
  CHECK(ParsePositiveU64("0", 4096u) == 4096u);
  CHECK(ParsePositiveU64("-1", 4096u) == 4096u);
  CHECK(ParsePositiveU64("-4294967296", 4096u) == 4096u);
  CHECK(ParsePositiveU64("+128", 4096u) == 4096u);
  CHECK(ParsePositiveU64("128abc", 4096u) == 4096u);
  CHECK(ParsePositiveU64("99999999999999999999999999999", 4096u) == 4096u);
  CHECK(ParsePositiveU64(" 256", 4096u) == 256u);
  CHECK(ParsePositiveU64("4294967296", 4096u) == 4294967296ull);

  CHECK(ClampQueryChunkEntities(0u) == 1u);
  CHECK(ClampQueryChunkEntities(1u) == 1u);
  CHECK(ClampQueryChunkEntities(4096u) == 4096u);
  CHECK(ClampQueryChunkEntities(4294967296ull) == (U32_MAX / 2u));
  CHECK(ClampQueryChunkEntities(U64_MAX) == (U32_MAX / 2u));
}
