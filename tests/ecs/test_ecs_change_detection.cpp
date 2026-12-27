#include <doctest.h>

#include <mosaic/core/jobsystem.hpp>
#include <mosaic/ecs/system_scheduler.hpp>
#include <mosaic/ecs/world.hpp>

#include <vector>

using namespace mosaic;
using ecs::Entity;

namespace {

struct CdPos {
  f32 x = 0.0f;
};

struct CdTag {
  i32 v = 0;
};

struct CdSparse {
  static constexpr ecs::StorageMode kStorageMode = ecs::StorageMode::Sparse;
  i32 value = 0;
};

} /* namespace */

TEST_CASE("ChangeDetection: Added<T> and Changed<T> track per-entity ticks "
          "accurately") {
  ecs::World world;
  const u32 t0 = world.CurrentTick(); /* tick 1 */

  const Entity a = world.CreateWith(CdPos{1.0f});
  const Entity b = world.CreateWith(CdPos{2.0f});
  CHECK(world.IsAdded<CdPos>(a, 0u));
  CHECK(world.IsChanged<CdPos>(a, 0u));

  /* Advance to tick 2: neither a nor b was added or changed after t0. */
  world.AdvanceTick();
  CHECK(world.View<const CdPos, ecs::Added<CdPos>>(t0).Empty());
  CHECK(world.View<const CdPos, ecs::Changed<CdPos>>(t0).Empty());

  /* Mutate ONLY entity `b` via Get<CdPos>; read `a` via const View (zero
   * dirtying). */
  world.Get<CdPos>(b).x = 20.0f;
  for (auto [e, p] : world.View<const CdPos>()) {
    (void)e;
    (void)p;
  }

  std::vector<Entity> changed_entities;
  for (auto [e, p] : world.View<const CdPos, ecs::Changed<CdPos>>(t0)) {
    (void)p;
    changed_entities.push_back(e);
  }
  REQUIRE(changed_entities.size() == 1u);
  CHECK(changed_entities[0] == b);

  /* Adding a brand-new entity `c` at tick 2 shows up in both Added and Changed.
   */
  const Entity c = world.CreateWith(CdPos{3.0f});
  std::vector<Entity> added_entities;
  for (auto [e, p] : world.View<const CdPos, ecs::Added<CdPos>>(t0)) {
    (void)p;
    added_entities.push_back(e);
  }
  REQUIRE(added_entities.size() == 1u);
  CHECK(added_entities[0] == c);
}

TEST_CASE("ChangeDetection: archetype migration preserves untouched component "
          "ticks") {
  ecs::World world;
  const Entity e = world.CreateWith(CdPos{5.0f});
  const u32 t1 = world.CurrentTick();

  world.AdvanceTick(); /* tick 2 */
  /* Adding CdTag migrates `e` to {CdPos, CdTag} - CdPos MUST NOT be marked
   * changed! */
  world.Add<CdTag>(e, CdTag{99});

  CHECK_FALSE(world.IsAdded<CdPos>(e, t1));
  CHECK_FALSE(world.IsChanged<CdPos>(e, t1));
  CHECK(world.IsAdded<CdTag>(e, t1));
  CHECK(world.IsChanged<CdTag>(e, t1));
}

TEST_CASE("ChangeDetection: View<Mut<T>> only marks changed when Write() is called") {
  ecs::World world;
  const Entity a = world.CreateWith(CdPos{1.0f});
  const Entity b = world.CreateWith(CdPos{10.0f});
  const u32 t1 = world.CurrentTick();

  world.AdvanceTick();
  for (auto [e, pos] : world.View<ecs::Mut<CdPos>>()) {
    (void)e;
    if (pos.Read().x > 5.0f)
      pos.Write().x += 1.0f;
  }

  CHECK_FALSE(world.IsChanged<CdPos>(a, t1));
  CHECK(world.IsChanged<CdPos>(b, t1));
  CHECK(world.GetConst<CdPos>(b).x == doctest::Approx(11.0f));
}

TEST_CASE("ChangeDetection: Sparse components support Added/Changed and Mut<T>") {
  ecs::World world;
  const Entity a = world.CreateWith(CdSparse{1});
  const Entity b = world.CreateWith(CdSparse{2});
  const u32 t1 = world.CurrentTick();

  world.AdvanceTick();
  for (auto [e, sp] : world.View<ecs::Mut<CdSparse>>()) {
    if (e == b)
      sp.Write().value = 22;
  }

  CHECK(world.View<const CdSparse, ecs::Added<CdSparse>>(t1).Empty());
  u32 changed = 0u;
  for (auto [e, sp] : world.View<const CdSparse, ecs::Changed<CdSparse>>(t1)) {
    CHECK(e == b);
    CHECK(sp.value == 22);
    ++changed;
  }
  CHECK(changed == 1u);
  CHECK_FALSE(world.IsChanged<CdSparse>(a, t1));
}

TEST_CASE("ChangeDetection: SystemScheduler supplies automatic per-system "
          "last_run_tick") {
  REQUIRE(jobsystem::Initialize(2));
  ecs::World world;
  ecs::CommandBuffer commands;
  ecs::ResourceContext resources;
  ecs::SystemScheduler scheduler;

  std::vector<u64> observed_counts;
  struct ChangeWatcher final : ecs::System {
    std::vector<u64> &counts;
    explicit ChangeWatcher(std::vector<u64> &c) : counts(c) {}
    ecs::SystemDescription Describe() const override {
      return {.name = "ChangeWatcher",
              .phase = ecs::SystemPhase::Update,
              .reads = ecs::ComponentIds<CdPos>()};
    }
    void Execute(ecs::SystemContext &ctx) override {
      counts.push_back(
          ctx.world->View<const CdPos, ecs::Changed<CdPos>>(ctx.last_run_tick).Count());
    }
  };

  REQUIRE(scheduler.Register(std::make_unique<ChangeWatcher>(observed_counts)).has_value());
  REQUIRE(scheduler.Build().has_value());

  const Entity a = world.CreateWith(CdPos{1.0f});
  (void)world.CreateWith(CdPos{2.0f});

  ecs::SystemContext ctx{.world = &world, .commands = commands, .resources = resources};

  /* Frame 1: last_run_tick == 0 -> sees both initial entities. */
  REQUIRE(scheduler.Run(ecs::SystemDomain::Simulation, ecs::SystemPhase::Update, ctx).has_value());
  REQUIRE(observed_counts.size() == 1u);
  CHECK(observed_counts[0] == 2u);

  /* Frame 2: advance tick, no edits -> sees 0 changed entities. */
  world.AdvanceTick();
  REQUIRE(scheduler.Run(ecs::SystemDomain::Simulation, ecs::SystemPhase::Update, ctx).has_value());
  REQUIRE(observed_counts.size() == 2u);
  CHECK(observed_counts[1] == 0u);

  /* Frame 3: advance tick, mutate `a` -> sees exactly 1 changed entity. */
  world.AdvanceTick();
  world.Get<CdPos>(a).x = 99.0f;
  REQUIRE(scheduler.Run(ecs::SystemDomain::Simulation, ecs::SystemPhase::Update, ctx).has_value());
  REQUIRE(observed_counts.size() == 3u);
  CHECK(observed_counts[2] == 1u);
}

TEST_CASE("ChangeDetection: a write later in the same step is reported exactly once") {
  ecs::World world;
  ecs::CommandBuffer commands;
  ecs::ResourceContext resources;
  ecs::SystemScheduler scheduler;
  const Entity a = world.CreateWith(CdPos{1.0f});

  /* Writes its own component through the query it reads: never reported back to it. */
  struct Reader final : ecs::System {
    std::vector<u64> &counts;
    explicit Reader(std::vector<u64> &c) : counts(c) {}
    ecs::SystemDescription Describe() const override {
      return {.name = "Reader", .phase = ecs::SystemPhase::Update};
    }
    void Execute(ecs::SystemContext &ctx) override {
      u64 seen = 0u;
      for (auto [e, pos] : ctx.world->View<CdPos, ecs::Changed<CdPos>>(ctx.last_run_tick)) {
        pos.x += 1.0f;
        ++seen;
      }
      counts.push_back(seen);
    }
  };
  struct Writer final : ecs::System {
    Entity target;
    bool &write;
    Writer(Entity t, bool &w) : target(t), write(w) {}
    ecs::SystemDescription Describe() const override {
      return {.name = "Writer", .phase = ecs::SystemPhase::Update, .after = {"Reader"}};
    }
    void Execute(ecs::SystemContext &ctx) override {
      if (write)
        ctx.world->Get<CdPos>(target).x = 5.0f;
    }
  };

  std::vector<u64> counts;
  bool write = false;
  REQUIRE(scheduler.Register(std::make_unique<Reader>(counts)).has_value());
  REQUIRE(scheduler.Register(std::make_unique<Writer>(a, write)).has_value());
  REQUIRE(scheduler.Build().has_value());
  ecs::SystemContext ctx{
      .world = &world, .commands = commands, .resources = resources, .deterministic = true};
  const auto run = [&] {
    REQUIRE(scheduler.Run(ecs::SystemDomain::Simulation, ecs::SystemPhase::Update, ctx));
  };

  run(); /* first run sees everything */
  run(); /* its own writes are not reported */
  write = true;
  run(); /* the writer runs after the reader */
  write = false;
  run();
  run();
  CHECK(counts == std::vector<u64>{1u, 0u, 0u, 1u, 0u});

  /* A cleared world keeps counting, so new entities are still newer than last_run_tick. */
  world.Clear();
  (void)world.CreateWith(CdPos{2.0f});
  run();
  CHECK(counts.back() == 1u);
}

namespace mosaic::ecs {
struct WorldTickAccess {
  static void Skip(World &world, u32 ticks) { world.world_tick_ += ticks; }
};
} /* namespace mosaic::ecs */

TEST_CASE("ChangeDetection: an untouched component never wraps round to look changed") {
  ecs::World world;
  ecs::CommandBuffer commands;
  ecs::ResourceContext resources;
  ecs::SystemScheduler scheduler;
  const Entity a = world.CreateWith(CdPos{1.0f});
  const Entity b = world.CreateWith(CdSparse{1});

  struct Watcher final : ecs::System {
    u64 &seen;
    explicit Watcher(u64 &s) : seen(s) {}
    ecs::SystemDescription Describe() const override {
      return {.name = "Watcher", .phase = ecs::SystemPhase::Update};
    }
    void Execute(ecs::SystemContext &ctx) override {
      seen = ctx.world->View<const CdPos, ecs::Changed<CdPos>>(ctx.last_run_tick).Count() +
             ctx.world->View<const CdSparse, ecs::Changed<CdSparse>>(ctx.last_run_tick).Count();
    }
  };
  u64 seen = 0u;
  REQUIRE(scheduler.Register(std::make_unique<Watcher>(seen)).has_value());
  ecs::SystemContext ctx{
      .world = &world, .commands = commands, .resources = resources, .deterministic = true};
  const auto run = [&] {
    REQUIRE(scheduler.Run(ecs::SystemDomain::Simulation, ecs::SystemPhase::Update, ctx));
  };

  run();
  CHECK(seen == 2u);
  /* Far past half the tick range, and once round the whole of it. */
  for (u32 hop = 0u; hop < 10u; ++hop) {
    ecs::WorldTickAccess::Skip(world, 1u << 29);
    run();
    CHECK(seen == 0u);
  }

  world.Get<CdPos>(a).x = 2.0f;
  world.Get<CdSparse>(b).value = 2;
  run();
  CHECK(seen == 2u);
}
