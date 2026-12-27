#include <doctest.h>

#include <mosaic/core/jobsystem.hpp>
#include <mosaic/ecs/world.hpp>

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

using namespace mosaic;
using ecs::Entity;

namespace {

struct ArchPos {
  f32 x = 0.0f;
  f32 y = 0.0f;
  f32 z = 0.0f;
};

struct ArchVel {
  f32 dx = 0.0f;
  f32 dy = 0.0f;
  f32 dz = 0.0f;
};

struct ArchRich {
  std::string label;
  std::vector<i32> values;
};

struct alignas(64) ArchSimd {
  f32 lanes[16] = {};
};

struct ArchMoveOnly {
  std::unique_ptr<int> token;
};

struct SparseTag {};

struct SparsePayload {
  static constexpr ecs::StorageMode kStorageMode = ecs::StorageMode::Sparse;
  i32 code = 0;
};

struct HotReloadableComp {
  inline static int live_instances = 0;
  i32 value = 0;

  HotReloadableComp() { ++live_instances; }
  explicit HotReloadableComp(i32 v) : value(v) { ++live_instances; }
  HotReloadableComp(const HotReloadableComp &o) : value(o.value) { ++live_instances; }
  HotReloadableComp(HotReloadableComp &&o) noexcept : value(o.value) { ++live_instances; }
  HotReloadableComp &operator=(const HotReloadableComp &) = default;
  HotReloadableComp &operator=(HotReloadableComp &&) noexcept = default;
  ~HotReloadableComp() { --live_instances; }
};

} /* namespace */

TEST_CASE("Hybrid ECS: Archetype SoA migrations preserve non-trivial data and "
          "over-alignment") {
  ecs::World world;
  const u32 initial_archetypes = world.ArchetypeCount();
  CHECK(initial_archetypes == 1u); /* empty archetype */

  const Entity a = world.Create();
  const Entity b = world.Create();

  world.Add<ArchPos>(a, ArchPos{1.0f, 2.0f, 3.0f});
  world.Add<ArchRich>(a, ArchRich{"alpha", {10, 20, 30}});
  world.Add<ArchSimd>(a);
  world.Add<ArchMoveOnly>(a, ArchMoveOnly{std::make_unique<int>(77)});

  world.Add<ArchPos>(b, ArchPos{4.0f, 5.0f, 6.0f});
  world.Add<ArchRich>(b, ArchRich{"beta", {40, 50}});
  world.Add<ArchSimd>(b);

  /* Over-aligned column preserves 64-byte alignment. */
  const auto *simd_a = world.TryGet<ArchSimd>(a);
  const auto *simd_b = world.TryGet<ArchSimd>(b);
  REQUIRE(simd_a != nullptr);
  REQUIRE(simd_b != nullptr);
  CHECK(reinterpret_cast<std::uintptr_t>(simd_a) % 64u == 0u);
  CHECK(reinterpret_cast<std::uintptr_t>(simd_b) % 64u == 0u);

  /* Removing a middle component migrates `a` cleanly without corrupting
   * siblings. */
  world.Remove<ArchSimd>(a);
  CHECK_FALSE(world.Has<ArchSimd>(a));
  REQUIRE(world.Has<ArchRich>(a));
  CHECK(world.Get<ArchRich>(a).label == "alpha");
  CHECK(world.Get<ArchRich>(a).values == std::vector<i32>{10, 20, 30});
  REQUIRE(world.Get<ArchMoveOnly>(a).token != nullptr);
  CHECK(*world.Get<ArchMoveOnly>(a).token == 77);
  CHECK(world.Get<ArchPos>(a).z == doctest::Approx(3.0f));

  /* Entity `b` remained untouched in its archetype. */
  CHECK(world.Has<ArchSimd>(b));
  CHECK(world.Get<ArchRich>(b).label == "beta");
}

TEST_CASE("Hybrid ECS: CreateWith spawns into target archetype in a single "
          "transition") {
  ecs::World world;
  const u32 before = world.ArchetypeCount();

  const Entity e = world.CreateWith(ArchPos{1.0f, 2.0f, 3.0f}, ArchVel{4.0f, 5.0f, 6.0f},
                                    SparsePayload{99}, SparseTag{});
  /* Only ONE new archetype ({ArchPos, ArchVel}) was created - zero intermediate
     {ArchPos} archetype and zero fragmentation from SparsePayload / SparseTag.
   */
  CHECK(world.ArchetypeCount() == before + 1u);
  CHECK(world.Get<ArchPos>(e).x == doctest::Approx(1.0f));
  CHECK(world.Get<ArchVel>(e).dz == doctest::Approx(6.0f));
  CHECK(world.Get<SparsePayload>(e).code == 99);
  CHECK(world.Has<SparseTag>(e));
}

TEST_CASE("Hybrid ECS: Sparse/DontFragment components and empty tags never "
          "fragment archetypes") {
  ecs::World world;
  const Entity e1 = world.CreateWith(ArchPos{1.0f, 0.0f, 0.0f});
  const Entity e2 = world.CreateWith(ArchPos{2.0f, 0.0f, 0.0f});
  const u32 archetypes_after_pos = world.ArchetypeCount();

  world.Add<SparseTag>(e1);
  world.Add<SparsePayload>(e2, SparsePayload{42});
  CHECK(world.ArchetypeCount() == archetypes_after_pos);

  world.Remove<SparseTag>(e1);
  world.Remove<SparsePayload>(e2);
  CHECK(world.ArchetypeCount() == archetypes_after_pos);
}

TEST_CASE("Hybrid ECS: With/Without filters, mixed Archetype+Sparse views, and "
          "ForEachTable") {
  ecs::World world;
  const Entity e1 = world.CreateWith(ArchPos{1.0f, 0.0f, 0.0f}, ArchVel{10.0f, 0.0f, 0.0f});
  const Entity e2 =
      world.CreateWith(ArchPos{2.0f, 0.0f, 0.0f}, ArchVel{20.0f, 0.0f, 0.0f}, SparseTag{});
  const Entity e3 = world.CreateWith(ArchPos{3.0f, 0.0f, 0.0f}, SparsePayload{7});

  /* Without<SparseTag> filters out e2 even though e1 and e2 share an archetype.
   */
  u32 no_tag_count = 0u;
  for (auto [e, pos, vel] : world.View<ArchPos, const ArchVel, ecs::Without<SparseTag>>()) {
    CHECK(e == e1);
    pos.x += vel.dx;
    ++no_tag_count;
  }
  CHECK(no_tag_count == 1u);
  CHECK(world.Get<ArchPos>(e1).x == doctest::Approx(11.0f));

  /* Mixed Archetype + Sparse query intersects cleanly. */
  u32 mixed = 0u;
  for (auto [e, pos, sp] : world.View<const ArchPos, SparsePayload>()) {
    CHECK(e == e3);
    CHECK(pos.x == doctest::Approx(3.0f));
    sp.code += 1;
    ++mixed;
  }
  CHECK(mixed == 1u);
  CHECK(world.Get<SparsePayload>(e3).code == 8);

  /* With<ArchVel> requires ArchVel without yielding it; Without<ArchVel>
   * excludes e1/e2. */
  CHECK(world.View<const ArchPos, ecs::With<ArchVel>>().Count() == 2u);
  CHECK(world.View<const ArchPos, ecs::Without<ArchVel>>().Count() == 1u);

  /* ForEachTable provides raw contiguous SoA spans per matched archetype. */
  u32 table_calls = 0u;
  u64 span_total = 0u;
  world.View<ArchPos, const ArchVel>().ForEachTable(
      [&](std::span<const Entity> ents, std::span<ArchPos> pos, std::span<const ArchVel> vel) {
        ++table_calls;
        REQUIRE(ents.size() == pos.size());
        REQUIRE(ents.size() == vel.size());
        for (size_t i = 0; i < ents.size(); ++i)
          pos[i].y += vel[i].dx;
        span_total += ents.size();
      });
  CHECK(table_calls == 1u);
  CHECK(span_total == 2u);
  CHECK(world.Get<ArchPos>(e2).y == doctest::Approx(20.0f));
}

TEST_CASE("Hybrid ECS: CachedQuery auto-refreshes when new archetypes appear") {
  ecs::World world;
  auto cached = world.MakeCachedQuery<const ArchPos, ecs::Without<ArchVel>>();

  const Entity a = world.CreateWith(ArchPos{1.0f, 0.0f, 0.0f});
  CHECK(cached.View(world.CurrentTick()).Count() == 1u);
  const u64 ver1 = cached.CachedGraphVersion();

  /* Adding another entity to the SAME archetype does not change graph version.
   */
  const Entity b = world.CreateWith(ArchPos{2.0f, 0.0f, 0.0f});
  (void)a;
  (void)b;
  CHECK(cached.View(world.CurrentTick()).Count() == 2u);
  CHECK(cached.CachedGraphVersion() == ver1);

  /* Creating a brand-new matching archetype ({ArchPos, ArchRich}) bumps graph
   * version. */
  (void)world.CreateWith(ArchPos{3.0f, 0.0f, 0.0f}, ArchRich{"new", {}});
  CHECK(cached.View(world.CurrentTick()).Count() == 3u);
  CHECK(cached.CachedGraphVersion() != ver1);
  CHECK(cached.CachedArchetypeCount() == 2u);
}

TEST_CASE("Hybrid ECS: ResetComponent tears down archetype type cleanly and "
          "preserves siblings") {
  HotReloadableComp::live_instances = 0;
  ecs::World world;

  const Entity a = world.CreateWith(ArchPos{7.0f, 0.0f, 0.0f}, HotReloadableComp{10});
  const Entity b =
      world.CreateWith(ArchPos{8.0f, 0.0f, 0.0f}, ArchVel{1.0f, 0.0f, 0.0f}, HotReloadableComp{20});
  CHECK(HotReloadableComp::live_instances == 2);
  CHECK(world.ComponentCount<HotReloadableComp>() == 2u);

  const u64 epoch_before = world.StorageEpoch<HotReloadableComp>();
  world.ResetComponent(ecs::ComponentIdFor<HotReloadableComp>());

  CHECK(HotReloadableComp::live_instances == 0);
  CHECK(world.ComponentCount<HotReloadableComp>() == 0u);
  CHECK_FALSE(world.Has<HotReloadableComp>(a));
  CHECK_FALSE(world.Has<HotReloadableComp>(b));
  CHECK(world.StorageEpoch<HotReloadableComp>() > epoch_before);

  /* Surviving components on both entities remain intact. */
  CHECK(world.Get<ArchPos>(a).x == doctest::Approx(7.0f));
  CHECK(world.Get<ArchPos>(b).x == doctest::Approx(8.0f));
  CHECK(world.Get<ArchVel>(b).dx == doctest::Approx(1.0f));

  /* Re-adding after reload teardown re-registers type info and works cleanly.
   */
  world.Add<HotReloadableComp>(a, 99);
  CHECK(HotReloadableComp::live_instances == 1);
  CHECK(world.Get<HotReloadableComp>(a).value == 99);
}

TEST_CASE("Hybrid ECS: CloneEntityState deep-copies Archetype and Sparse "
          "components") {
  ecs::World world;
  const Entity e =
      world.CreateWith(ArchPos{3.0f, 4.0f, 5.0f}, ArchRich{"orig", {1, 2}}, SparsePayload{12});

  auto clone_res = world.CloneEntityState();
  REQUIRE(clone_res.has_value());
  ecs::World clone = std::move(*clone_res);
  CHECK(clone.InstanceId() != world.InstanceId());
  REQUIRE(clone.IsValid(e));
  CHECK(clone.Get<ArchPos>(e).y == doctest::Approx(4.0f));
  CHECK(clone.Get<ArchRich>(e).label == "orig");
  CHECK(clone.Get<SparsePayload>(e).code == 12);

  /* Mutating the clone does not affect the source world. */
  clone.Get<ArchRich>(e).label = "mutated";
  clone.Get<SparsePayload>(e).code = 99;
  CHECK(world.Get<ArchRich>(e).label == "orig");
  CHECK(world.Get<SparsePayload>(e).code == 12);
}

TEST_CASE("Hybrid ECS: ForEachParallel spans multiple archetypes losslessly") {
  REQUIRE(jobsystem::Initialize(4));
  ecs::World world;

  constexpr u32 kPerArch = 3000u; /* 6000 total > 4096 parallel threshold */
  for (u32 i = 0; i < kPerArch; ++i) {
    (void)world.CreateWith(ArchPos{1.0f, 0.0f, 0.0f});
    (void)world.CreateWith(ArchPos{2.0f, 0.0f, 0.0f}, ArchVel{1.0f, 0.0f, 0.0f});
  }

  std::atomic<u32> count{0u};
  std::atomic<u64> sum{0u};
  world.View<ArchPos>().ForEachParallel([&](Entity, ArchPos &p) {
    count.fetch_add(1u, std::memory_order_relaxed);
    sum.fetch_add(static_cast<u64>(p.x), std::memory_order_relaxed);
    p.z = 1.0f;
  });

  CHECK(count.load() == kPerArch * 2u);
  CHECK(sum.load() == static_cast<u64>(kPerArch) * 3u);
}
