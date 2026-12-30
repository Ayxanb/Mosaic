#include <doctest.h>

#include <memory>
#include <string>
#include <vector>

#include <mosaic/ecs/command_buffer.hpp>
#include <mosaic/ecs/profiling.hpp>
#include <mosaic/ecs/system_scheduler.hpp>
#include <mosaic/ecs/world.hpp>

namespace {

struct Position {
  int x = 0;
};

struct Velocity {
  int x = 0;
};

struct CountingSystem final : mosaic::ecs::System {
  explicit CountingSystem(unsigned &count) : count_(count) {}

  mosaic::ecs::SystemDescription Describe() const override {
    return {.name = "test.CountingSystem", .phase = mosaic::ecs::SystemPhase::Update};
  }

  void Execute(mosaic::ecs::SystemContext &context) override {
    ++count_;
    CHECK(context.world->EntityCount() == 1);
  }

  unsigned &count_;
};

} /* namespace */

TEST_CASE("ecs::World owns entity and component lifetime") {
  mosaic::ecs::World world;
  const mosaic::ecs::Entity entity = world.Create();

  world.Add<Position>(entity, Position{.x = 4});
  CHECK(world.IsValid(entity));
  CHECK(world.Has<Position>(entity));
  CHECK(world.TryGet<Velocity>(entity) == nullptr);
  CHECK(world.Get<Position>(entity).x == 4);

  world.Remove<Position>(entity);
  CHECK_FALSE(world.Has<Position>(entity));

  world.Add<Position>(entity);
  world.Destroy(entity);
  CHECK_FALSE(world.IsValid(entity));
  CHECK(world.TryGet<Position>(entity) == nullptr);
}

TEST_CASE("ecs::World View intersects sparse sets without a persistent cache") {
  mosaic::ecs::World world;
  const auto first = world.Create();
  const auto second = world.Create();

  world.Add<Position>(first, Position{.x = 1});
  world.Add<Velocity>(first, Velocity{.x = 3});
  world.Add<Position>(second, Position{.x = 7});

  unsigned count = 0;
  for (auto [entity, position, velocity] : world.View<Position, Velocity>()) {
    CHECK(entity == first);
    position.x += velocity.x;
    ++count;
  }

  CHECK(count == 1);
  CHECK(world.Get<Position>(first).x == 4);
}

TEST_CASE("ecs::World::Clear invalidates entities and resets the hierarchy cache") {
  mosaic::ecs::World world;
  const auto entity = world.Create();

  world.Hierarchy().MarkRebuilt();
  CHECK_FALSE(world.Hierarchy().NeedsRebuild());

  world.Clear();
  CHECK_FALSE(world.IsValid(entity));
  CHECK(world.Hierarchy().NeedsRebuild());

  const auto replacement = world.Create();
  CHECK(world.IsValid(replacement));
  CHECK(replacement != entity);
}

TEST_CASE("ecs::ResourceContext preserves const borrowed capabilities") {
  mosaic::ecs::ResourceContext resources;
  const Position readonly{.x = 8};
  resources.Set(&readonly);
  CHECK(resources.TryGet<const Position>() == &readonly);
  CHECK(resources.TryGet<Position>() == nullptr);
  const auto &read_context = resources;
  CHECK(read_context.TryGet<Position>() == &readonly);
  CHECK(mosaic::ecs::ResourceIdFor<const Position>() == mosaic::ecs::ResourceIdFor<Position>());

  Position writable{.x = 9};
  resources.Set(&writable);
  CHECK(resources.TryGet<Position>() == &writable);
  CHECK(read_context.TryGet<Position>() == &writable);
  resources.Remove<Position>();
  CHECK(resources.TryGet<Position>() == nullptr);
  CHECK(read_context.TryGet<Position>() == nullptr);
}

TEST_CASE("ecs::SystemScheduler executes the SystemContext contract") {
  mosaic::ecs::World world;
  mosaic::ecs::CommandBuffer commands;
  mosaic::ecs::ResourceContext resources;
  resources.Set<mosaic::ecs::World>(&world);
  mosaic::ecs::SystemContext context{
      .world = &world, .commands = commands, .resources = resources, .dt = 0.016f, .frame = 42};
  unsigned calls = 0;

  mosaic::ecs::SystemScheduler scheduler;
  REQUIRE(scheduler.Register(std::make_unique<CountingSystem>(calls)).has_value());
  REQUIRE(scheduler.Build().has_value());
  const auto entity = world.Create();
  CHECK(world.IsValid(entity));
  REQUIRE(scheduler
              .Run(mosaic::ecs::SystemDomain::Simulation, mosaic::ecs::SystemPhase::Update, context)
              .has_value());

  CHECK(calls == 1);
}

namespace {

struct DestroyArchHandle {
  int handle = 0;
};

struct DestroyArchMeta {
  int tag = 0;
};

struct DestroySparseHandle {
  static constexpr mosaic::ecs::StorageMode kStorageMode = mosaic::ecs::StorageMode::Sparse;
  int id = 0;
};

struct DestroyEmptyTag {};

struct DestroyHookLog {
  int destroy_calls = 0;
  int arch_handle_calls = 0;
  int arch_meta_calls = 0;
  int sparse_handle_calls = 0;
  int tag_calls = 0;
  int observed_arch_handle = -1;
  int observed_arch_meta = -1;
  int observed_sparse_id = -1;
  bool destroy_before_removes = true;
};

} /* namespace */

TEST_CASE("ecs::World::Destroy fires on_remove hooks for archetype and sparse components") {
  mosaic::ecs::World world;
  DestroyHookLog log;

  world.RegisterOnDestroy(
      [](mosaic::ecs::World &w, mosaic::ecs::Entity e, void *ud) {
        auto *l = static_cast<DestroyHookLog *>(ud);
        ++l->destroy_calls;
        CHECK(w.IsValid(e));
        CHECK(l->arch_handle_calls == 0);
        CHECK(l->arch_meta_calls == 0);
        CHECK(l->sparse_handle_calls == 0);
      },
      &log);

  world.RegisterOnComponentRemoved<DestroyArchHandle>(
      [](mosaic::ecs::World &w, mosaic::ecs::Entity e, void *ud) {
        auto *l = static_cast<DestroyHookLog *>(ud);
        ++l->arch_handle_calls;
        if (l->destroy_calls == 0)
          l->destroy_before_removes = false;
        CHECK(w.IsValid(e));
        const auto *h = w.TryGet<DestroyArchHandle>(e);
        REQUIRE(h != nullptr);
        l->observed_arch_handle = h->handle;
        /* Sibling components must remain readable during removal hooks. */
        const auto *s = w.TryGet<DestroySparseHandle>(e);
        REQUIRE(s != nullptr);
        CHECK(s->id == 77);
      },
      &log);

  world.RegisterOnComponentRemoved<DestroyArchMeta>(
      [](mosaic::ecs::World &w, mosaic::ecs::Entity e, void *ud) {
        auto *l = static_cast<DestroyHookLog *>(ud);
        ++l->arch_meta_calls;
        CHECK(w.IsValid(e));
        const auto *m = w.TryGet<DestroyArchMeta>(e);
        REQUIRE(m != nullptr);
        l->observed_arch_meta = m->tag;
      },
      &log);

  world.RegisterOnComponentRemoved<DestroySparseHandle>(
      [](mosaic::ecs::World &w, mosaic::ecs::Entity e, void *ud) {
        auto *l = static_cast<DestroyHookLog *>(ud);
        ++l->sparse_handle_calls;
        CHECK(w.IsValid(e));
        const auto *s = w.TryGet<DestroySparseHandle>(e);
        REQUIRE(s != nullptr);
        l->observed_sparse_id = s->id;
        /* Archetype data must still be readable when sparse removal hook runs. */
        const auto *h = w.TryGet<DestroyArchHandle>(e);
        REQUIRE(h != nullptr);
        CHECK(h->handle == 42);
      },
      &log);

  world.RegisterOnComponentRemoved<DestroyEmptyTag>(
      [](mosaic::ecs::World &w, mosaic::ecs::Entity e, void *ud) {
        auto *l = static_cast<DestroyHookLog *>(ud);
        ++l->tag_calls;
        CHECK(w.IsValid(e));
        CHECK(w.Has<DestroyEmptyTag>(e));
      },
      &log);

  const mosaic::ecs::Entity e = world.Create();
  world.Add<DestroyArchHandle>(e, DestroyArchHandle{.handle = 42});
  world.Add<DestroyArchMeta>(e, DestroyArchMeta{.tag = 99});
  world.Add<DestroySparseHandle>(e, DestroySparseHandle{.id = 77});
  world.Add<DestroyEmptyTag>(e);

  world.Destroy(e);

  CHECK_FALSE(world.IsValid(e));
  CHECK(log.destroy_calls == 1);
  CHECK(log.destroy_before_removes);
  CHECK(log.arch_handle_calls == 1);
  CHECK(log.arch_meta_calls == 1);
  CHECK(log.sparse_handle_calls == 1);
  CHECK(log.tag_calls == 1);
  CHECK(log.observed_arch_handle == 42);
  CHECK(log.observed_arch_meta == 99);
  CHECK(log.observed_sparse_id == 77);
}

TEST_CASE("ecs::World::Destroy handles sparse-only, CommandBuffer, re-entrancy, and cross-remove") {
  mosaic::ecs::World world;
  int arch_calls = 0;
  int sparse_calls = 0;

  world.RegisterOnComponentRemoved<DestroyArchHandle>(
      [](mosaic::ecs::World &w, mosaic::ecs::Entity e, void *ud) {
        ++(*static_cast<int *>(ud));
        /* Re-entrant Destroy must be a no-op; removing sibling sparse component
           must not cause Destroy to double-fire the sibling's removal hook. */
        w.Destroy(e);
        w.Remove<DestroySparseHandle>(e);
      },
      &arch_calls);

  world.RegisterOnComponentRemoved<DestroySparseHandle>(
      [](mosaic::ecs::World &w, mosaic::ecs::Entity e, void *ud) {
        ++(*static_cast<int *>(ud));
        const auto *s = w.TryGet<DestroySparseHandle>(e);
        REQUIRE(s != nullptr);
        CHECK(s->id > 0);
      },
      &sparse_calls);

  const auto both = world.Create();
  world.Add<DestroyArchHandle>(both, DestroyArchHandle{.handle = 1});
  world.Add<DestroySparseHandle>(both, DestroySparseHandle{.id = 2});
  world.Destroy(both);
  CHECK_FALSE(world.IsValid(both));
  CHECK(arch_calls == 1);
  CHECK(sparse_calls == 1);

  /* Sparse-only entity destroyed via CommandBuffer::Destroy. */
  const auto sparse_only = world.Create();
  world.Add<DestroySparseHandle>(sparse_only, DestroySparseHandle{.id = 15});
  mosaic::ecs::CommandBuffer commands;
  commands.Destroy(sparse_only);
  commands.Flush(world);
  CHECK_FALSE(world.IsValid(sparse_only));
  CHECK(sparse_calls == 2);
}

TEST_CASE("ecs::World::Remove survives hooks that invalidate the component being removed") {
  using mosaic::ecs::Entity;
  using mosaic::ecs::World;

  SUBCASE("hook resets the component storage") {
    World world;
    world.RegisterOnComponentRemoved<DestroySparseHandle>([](World &w, Entity, void *) {
      w.ResetComponent(mosaic::ecs::ComponentIdFor<DestroySparseHandle>());
    });
    const Entity e = world.Create();
    world.Add<DestroySparseHandle>(e);
    world.Remove<DestroySparseHandle>(e);
    CHECK(world.IsValid(e));
    CHECK_FALSE(world.Has<DestroySparseHandle>(e));
  }

  SUBCASE("hook clears the world") {
    World world;
    world.RegisterOnComponentRemoved<DestroySparseHandle>(
        [](World &w, Entity, void *) { w.Clear(); });
    const Entity e = world.Create();
    world.Add<DestroySparseHandle>(e);
    world.Remove<DestroySparseHandle>(e);
    CHECK(world.EntityCount() == 0u);
  }

  SUBCASE("hook destroys the entity and its slot is reused") {
    static Entity replacement;
    static bool replaced;
    replaced = false;
    const auto recycle = [](World &w, Entity e, void *) {
      if (replaced)
        return;
      replaced = true;
      w.Destroy(e);
      replacement = w.Create();
      w.Add<DestroySparseHandle>(replacement, DestroySparseHandle{.id = 5});
      w.Add<DestroyArchHandle>(replacement, DestroyArchHandle{.handle = 6});
    };
    World world;
    world.RegisterOnComponentRemoved<DestroySparseHandle>(recycle);
    world.RegisterOnComponentRemoved<DestroyArchHandle>(recycle);
    const Entity e = world.Create();
    world.Add<DestroySparseHandle>(e);
    world.Add<DestroyArchHandle>(e);

    SUBCASE("sparse") { world.Remove<DestroySparseHandle>(e); }
    SUBCASE("archetype") { world.Remove<DestroyArchHandle>(e); }

    REQUIRE(replacement.index == e.index);
    CHECK(world.Get<DestroySparseHandle>(replacement).id == 5);
    CHECK(world.Get<DestroyArchHandle>(replacement).handle == 6);
  }
}

TEST_CASE("ecs::World never drops a component value that is already attached") {
  mosaic::ecs::World world;

  /* CreateWith's explicit value wins over a default attached by an added hook. */
  world.RegisterOnComponentAdded<DestroyArchHandle>(
      [](mosaic::ecs::World &w, mosaic::ecs::Entity e, void *) {
        if (!w.Has<DestroySparseHandle>(e))
          w.Add<DestroySparseHandle>(e);
      });
  const auto e = world.CreateWith(DestroyArchHandle{.handle = 1}, DestroySparseHandle{.id = 2});
  CHECK(world.Get<DestroySparseHandle>(e).id == 2);

  /* Deferred adds cannot see each other, so the last record wins. */
  mosaic::ecs::CommandBuffer commands;
  commands.Add<DestroyArchHandle>(e, DestroyArchHandle{.handle = 10});
  commands.Add<DestroySparseHandle>(e, DestroySparseHandle{.id = 20});
  commands.Add<DestroySparseHandle>(e, DestroySparseHandle{.id = 21});
  commands.Flush(world);
  CHECK(world.Get<DestroyArchHandle>(e).handle == 10);
  CHECK(world.Get<DestroySparseHandle>(e).id == 21);
}

TEST_CASE("ecs::World::Clear drops per-world type info") {
  mosaic::ecs::World world;
  world.Add<DestroyArchHandle>(world.Create());
  const mosaic::ecs::ComponentId id = mosaic::ecs::ComponentIdFor<DestroyArchHandle>();
  REQUIRE(mosaic::ecs::detail::WorldAccess::Archetypes(world).HasTypeInfo(id));

  world.Clear();
  CHECK_FALSE(mosaic::ecs::detail::WorldAccess::Archetypes(world).HasTypeInfo(id));

  const auto e = world.Create();
  world.Add<DestroyArchHandle>(e, DestroyArchHandle{.handle = 3});
  CHECK(world.Get<DestroyArchHandle>(e).handle == 3);
}

TEST_CASE("ecs::CommandBuffer keeps what a hook records during Flush for the next one") {
  struct Trigger {
    int x = 0;
  };
  struct Spawned {
    int x = 0;
  };
  mosaic::ecs::World world;
  mosaic::ecs::CommandBuffer commands;
  world.RegisterOnComponentAdded<Trigger>(
      [](mosaic::ecs::World &w, mosaic::ecs::Entity, void *buffer) {
        auto &recording = *static_cast<mosaic::ecs::CommandBuffer *>(buffer);
        /* Enough records to reallocate the stream being flushed. */
        for (int i = 0; i < 200; ++i)
          recording.Create(Spawned{i});
        recording.Flush(w);
      },
      &commands);

  commands.Create(Trigger{1});
  commands.Create(Trigger{2});
  commands.Flush(world);
  CHECK(world.ComponentCount<Trigger>() == 2u);
  CHECK(world.ComponentCount<Spawned>() == 0u);

  commands.Flush(world);
  CHECK(world.ComponentCount<Spawned>() == 400u);
  CHECK(commands.Empty());
}

TEST_CASE("ecs::World::CopyHooks takes over hooks without calling them") {
  struct Counts {
    int added = 0;
    int removed = 0;
    int destroyed = 0;
  } counts;
  struct Marked {
    int value = 0;
  };
  mosaic::ecs::World first;
  first.RegisterOnComponentAdded<Marked>([](mosaic::ecs::World &, mosaic::ecs::Entity,
                                            void *to) { ++static_cast<Counts *>(to)->added; },
                                         &counts);
  first.RegisterOnComponentRemoved<Marked>([](mosaic::ecs::World &, mosaic::ecs::Entity,
                                              void *to) { ++static_cast<Counts *>(to)->removed; },
                                           &counts);
  first.RegisterOnDestroy([](mosaic::ecs::World &, mosaic::ecs::Entity,
                             void *to) { ++static_cast<Counts *>(to)->destroyed; },
                          &counts);

  mosaic::ecs::World second;
  const mosaic::ecs::Entity before = second.Create();
  second.Add<Marked>(before);
  second.CopyHooks(first);
  second.CopyHooks(first);
  CHECK(counts.added == 0);
  second.Add<Marked>(second.Create());
  CHECK(counts.added == 1);
  second.Destroy(before);
  CHECK(counts.removed == 1);
  CHECK(counts.destroyed == 1);
}

TEST_CASE("CommandBuffer::Flush survives a hook that destroys the entity being created") {
  mosaic::ecs::World world;
  mosaic::ecs::CommandBuffer cmd;
  mosaic::ecs::Entity killed = mosaic::ecs::InvalidEntity;
  world.RegisterOnComponentAdded<Velocity>(
      [](mosaic::ecs::World &w, mosaic::ecs::Entity e, void *user) {
        *static_cast<mosaic::ecs::Entity *>(user) = e;
        w.Destroy(e);
      },
      &killed);

  cmd.Create(Velocity{3}, Position{});
  cmd.Create<Position>();
  cmd.Flush(world);
  CHECK(killed.IsValid());
  CHECK(world.EntityCount() == 1u);

  mosaic::ecs::detail::QueryProfileSession session;
  session.Add(0u, 1.5);
  session.Add(100u, 2.5);
  session.Add(U32_MAX, 3.0);
  CHECK(session.Sum() == doctest::Approx(7.0));
}

namespace {
struct SparseKiller {
  static constexpr mosaic::ecs::StorageMode kStorageMode = mosaic::ecs::StorageMode::Sparse;
  int value = 0;
};
struct SparseVictim {
  static constexpr mosaic::ecs::StorageMode kStorageMode = mosaic::ecs::StorageMode::Sparse;
  int value = 0;
};
struct ArchA {
  int a = 0;
};
struct ArchB {
  int b = 0;
};
} /* namespace */

TEST_CASE(
    "ecs::World: add-hook destroying entity mid-CreateWith and mid-AttachBatch stops safely") {
  /* Case 1: Type-erased CreateWith with two sparse components where the first add-hook destroys
     the entity must not abort on the second sparse component or fire archetype hooks on dead e. */
  {
    mosaic::ecs::World world;
    int victim_hooks = 0;
    int arch_hooks = 0;
    world.RegisterOnComponentAdded<SparseKiller>(
        [](mosaic::ecs::World &w, mosaic::ecs::Entity e, void *) { w.Destroy(e); });
    world.RegisterOnComponentAdded<SparseVictim>(
        [](mosaic::ecs::World &, mosaic::ecs::Entity, void *u) { ++*static_cast<int *>(u); },
        &victim_hooks);
    world.RegisterOnComponentAdded<ArchA>(
        [](mosaic::ecs::World &, mosaic::ecs::Entity, void *u) { ++*static_cast<int *>(u); },
        &arch_hooks);

    std::vector<mosaic::ecs::World::DefaultComponent> comps{
        mosaic::ecs::World::DescribeDefaultComponent<SparseKiller>(),
        mosaic::ecs::World::DescribeDefaultComponent<SparseVictim>(),
        mosaic::ecs::World::DescribeDefaultComponent<ArchA>(),
    };
    std::sort(comps.begin(), comps.end(),
              [](const auto &lhs, const auto &rhs) { return lhs.id < rhs.id; });

    const mosaic::ecs::Entity e = world.CreateWith(comps);
    CHECK_FALSE(world.IsValid(e));
    CHECK(victim_hooks == 0);
    CHECK(arch_hooks == 0);
  }

  /* Case 2: Templated CreateWith / AttachBatch where ArchA's first hook destroys the entity
     must not invoke ArchA's second hook, ArchB's hook, or SparseVictim's hook. */
  {
    mosaic::ecs::World world;
    int second_hooks = 0;
    world.RegisterOnComponentAdded<ArchA>(
        [](mosaic::ecs::World &w, mosaic::ecs::Entity e, void *) { w.Destroy(e); });
    world.RegisterOnComponentAdded<ArchA>(
        [](mosaic::ecs::World &, mosaic::ecs::Entity, void *u) { ++*static_cast<int *>(u); },
        &second_hooks);
    world.RegisterOnComponentAdded<ArchB>(
        [](mosaic::ecs::World &, mosaic::ecs::Entity, void *u) { ++*static_cast<int *>(u); },
        &second_hooks);
    world.RegisterOnComponentAdded<SparseVictim>(
        [](mosaic::ecs::World &, mosaic::ecs::Entity, void *u) { ++*static_cast<int *>(u); },
        &second_hooks);

    const mosaic::ecs::Entity e = world.CreateWith(ArchA{1}, ArchB{2}, SparseVictim{3});
    CHECK_FALSE(world.IsValid(e));
    CHECK(second_hooks == 0);
  }
}

namespace {

struct MoveOnly {
  std::unique_ptr<int> value;
};

struct SparseLabel {
  static constexpr mosaic::ecs::StorageMode kStorageMode = mosaic::ecs::StorageMode::Sparse;
  std::string text;
};

struct Owns {};

} /* namespace */

TEST_CASE("World::MoveEntitiesFrom takes over components, relations and nothing else") {
  mosaic::ecs::World target;
  const mosaic::ecs::Entity resident = target.CreateWith(Position{.x = 1}, SparseLabel{"resident"});
  int added = 0;
  target.RegisterOnComponentAdded<Position>(
      [](mosaic::ecs::World &world, mosaic::ecs::Entity entity, void *count) {
        CHECK(world.Has<Position>(entity));
        ++*static_cast<int *>(count);
      },
      &added);

  mosaic::ecs::World source;
  int source_hooks = 0;
  source.RegisterOnDestroy(
      [](mosaic::ecs::World &, mosaic::ecs::Entity, void *count) { ++*static_cast<int *>(count); },
      &source_hooks);
  const mosaic::ecs::Entity gone = source.Create();
  std::vector<mosaic::ecs::Entity> old;
  for (int i = 0; i < 100; ++i) {
    old.push_back(source.CreateWith(Position{.x = 100 + i}, MoveOnly{std::make_unique<int>(i)}));
    if (i % 2 == 0)
      source.Add<SparseLabel>(old.back(), SparseLabel{"label " + std::to_string(i)});
    if (i % 10 == 0)
      source.Add<Velocity>(old.back(), Velocity{.x = i});
  }
  const mosaic::ecs::Entity bare = source.Create();
  source.Destroy(gone);
  source_hooks = 0;
  source.AddRelation<Owns>(old[3], old[7]);

  const mosaic::u32 before = target.CurrentTick();
  target.AdvanceTick();
  const std::vector<mosaic::ecs::Entity> moved = target.MoveEntitiesFrom(source);

  CHECK(source.EntityCount() == 0u);
  CHECK(source_hooks == 0);
  CHECK(target.EntityCount() == 102u);
  CHECK(added == 100);
  CHECK_FALSE(moved[gone.index].IsValid());
  REQUIRE(target.IsValid(moved[bare.index]));
  for (int i = 0; i < 100; ++i) {
    const mosaic::ecs::Entity entity = moved[old[i].index];
    REQUIRE(target.IsValid(entity));
    CHECK(target.GetConst<Position>(entity).x == 100 + i);
    CHECK(*target.GetConst<MoveOnly>(entity).value == i);
    CHECK(target.Has<SparseLabel>(entity) == (i % 2 == 0));
    if (i % 2 == 0)
      CHECK(target.GetConst<SparseLabel>(entity).text == "label " + std::to_string(i));
    CHECK(target.Has<Velocity>(entity) == (i % 10 == 0));
    CHECK(target.IsAdded<Position>(entity, before));
  }
  CHECK(target.HasRelation<Owns>(moved[old[3].index], moved[old[7].index]));
  CHECK(target.GetConst<Position>(resident).x == 1);
  CHECK(target.GetConst<SparseLabel>(resident).text == "resident");
  CHECK_FALSE(target.IsAdded<Position>(resident, before));

  /* The entities live on like any other: they move between archetypes and are destroyed. */
  target.Remove<Velocity>(moved[old[10].index]);
  CHECK(target.GetConst<Position>(moved[old[10].index]).x == 110);
  target.Destroy(moved[old[11].index]);
  CHECK(target.GetConst<Position>(moved[old[99].index]).x == 199);

  /* The source can be filled and moved again. */
  const mosaic::ecs::Entity again = source.CreateWith(Position{.x = 7});
  const std::vector<mosaic::ecs::Entity> second = target.MoveEntitiesFrom(source);
  CHECK(target.GetConst<Position>(second[again.index]).x == 7);
}
