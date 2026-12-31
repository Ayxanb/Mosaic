#include <doctest.h>

#include <mosaic/ecs/command_buffer.hpp>
#include <mosaic/ecs/world.hpp>

#include <algorithm>

using namespace mosaic;
using ecs::Entity;

namespace {

struct Targeting {};
struct RelPos {
  f32 x = 0.0f;
};

} /* namespace */

TEST_CASE("Relations: DontFragment multi-target relations create zero new "
          "archetypes") {
  ecs::World world;
  const Entity parent = world.CreateWith(RelPos{0.0f});
  const Entity child1 = world.CreateWith(RelPos{1.0f});
  const Entity child2 = world.CreateWith(RelPos{2.0f});
  const Entity enemy = world.CreateWith(RelPos{9.0f});

  const u32 archetypes_before = world.ArchetypeCount();

  world.AddRelation<ecs::ChildOf>(child1, parent);
  world.AddRelation<ecs::ChildOf>(child2, parent);
  world.AddRelation<Targeting>(child1, enemy);
  world.AddRelation<Targeting>(child1, parent); /* multi-target on same relation */

  /* Adding arbitrary relations never fragments archetypes. */
  CHECK(world.ArchetypeCount() == archetypes_before);

  CHECK(world.HasRelation<ecs::ChildOf>(child1, parent));
  CHECK(world.HasRelation<ecs::ChildOf>(child2, parent));
  CHECK_FALSE(world.HasRelation<ecs::ChildOf>(parent, child1));

  CHECK(world.Targets<ecs::ChildOf>(child1).size() == 1u);
  CHECK(world.Sources<ecs::ChildOf>(parent).size() == 2u);
  CHECK(world.Targets<Targeting>(child1).size() == 2u);

  /* Duplicate add is idempotent. */
  world.AddRelation<ecs::ChildOf>(child1, parent);
  CHECK(world.Sources<ecs::ChildOf>(parent).size() == 2u);

  /* Removing one edge updates both outgoing and incoming lists. */
  world.RemoveRelation<Targeting>(child1, enemy);
  CHECK_FALSE(world.HasRelation<Targeting>(child1, enemy));
  CHECK(world.HasRelation<Targeting>(child1, parent));
  CHECK(world.Targets<Targeting>(child1).size() == 1u);
  CHECK(world.Sources<Targeting>(enemy).empty());
}

TEST_CASE("Relations: World::Destroy cleans up both outgoing and incoming edges") {
  ecs::World world;
  const Entity parent = world.Create();
  const Entity child1 = world.Create();
  const Entity child2 = world.Create();

  world.AddRelation<ecs::ChildOf>(child1, parent);
  world.AddRelation<ecs::ChildOf>(child2, parent);
  world.AddRelation<Targeting>(parent, child1);

  world.Destroy(parent);
  CHECK_FALSE(world.IsValid(parent));
  CHECK(world.Targets<ecs::ChildOf>(child1).empty());
  CHECK(world.Targets<ecs::ChildOf>(child2).empty());
  CHECK(world.Sources<Targeting>(child1).empty());

  /* Destroy on stale handle or querying with stale handle returns empty safely.
   */
  CHECK_FALSE(world.HasRelation<ecs::ChildOf>(child1, parent));
  CHECK(world.Sources<ecs::ChildOf>(parent).empty());
}

TEST_CASE("Relations: CommandBuffer deferred AddRelation/RemoveRelation and "
          "CloneEntityState") {
  ecs::World world;
  ecs::CommandBuffer commands;
  const Entity a = world.Create();
  const Entity b = world.Create();

  commands.AddRelation<ecs::ChildOf>(a, b);
  CHECK_FALSE(world.HasRelation<ecs::ChildOf>(a, b));
  commands.Flush(world);
  CHECK(world.HasRelation<ecs::ChildOf>(a, b));

  auto cloned_res = world.CloneEntityState();
  REQUIRE(cloned_res.has_value());
  ecs::World cloned = std::move(*cloned_res);
  CHECK(cloned.HasRelation<ecs::ChildOf>(a, b));
  CHECK(cloned.Sources<ecs::ChildOf>(b).size() == 1u);

  commands.RemoveRelation<ecs::ChildOf>(a, b);
  commands.Flush(world);
  CHECK_FALSE(world.HasRelation<ecs::ChildOf>(a, b));
  CHECK(cloned.HasRelation<ecs::ChildOf>(a, b));
}

TEST_CASE("Relations: a busy entity keeps its edges in order when another is destroyed") {
  ecs::World world;
  const Entity hub = world.Create();
  std::vector<Entity> leaves;
  for (u32 i = 0u; i < 20'000u; ++i) {
    leaves.push_back(world.Create());
    world.AddRelation<Targeting>(leaves.back(), hub);
    world.AddRelation<Targeting>(hub, leaves.back());
  }
  world.AddRelation<Targeting>(leaves[7], hub); /* already there */
  CHECK(std::ranges::equal(world.Sources<Targeting>(hub), leaves));
  CHECK(std::ranges::equal(world.Targets<Targeting>(hub), leaves));

  world.Destroy(leaves[3]);
  leaves.erase(leaves.begin() + 3);
  CHECK(std::ranges::equal(world.Sources<Targeting>(hub), leaves));
  CHECK(std::ranges::equal(world.Targets<Targeting>(hub), leaves));

  world.RemoveRelation<Targeting>(leaves[1], hub);
  CHECK(world.HasRelation<Targeting>(hub, leaves[1]));
  CHECK_FALSE(world.HasRelation<Targeting>(leaves[1], hub));
  CHECK(world.Sources<Targeting>(hub).size() == leaves.size() - 1u);
}
