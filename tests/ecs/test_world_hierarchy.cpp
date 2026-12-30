#include <doctest.h>
#include <mosaic/ecs/components_core.hpp>

#include <mosaic/ecs/transforms.hpp>
#include <mosaic/ecs/world_hierarchy.hpp>

using namespace mosaic;

TEST_CASE("World transforms: late propagation preserves previous-frame poses") {
  ecs::World world;
  const auto parent = world.Create();
  const auto child = world.Create();
  ecs::AddTransform(world, parent);
  ecs::AddTransform(world, child);
  world.Get<ecs::TransformComponent>(parent).position.x = 1.0f;
  world.Get<ecs::TransformComponent>(child).position.x = 2.0f;
  REQUIRE(world::TrySetParent(world, child, parent));
  world::UpdateTransforms(world, 7);
  REQUIRE(world.Get<ecs::WorldTransformComponent>(child).world[3].x == doctest::Approx(3.0f));
  auto &pose = world.Get<ecs::TransformComponent>(parent);
  pose.position.x = 4.0f;
  pose.dirty = true;
  world::UpdateTransforms(world, 8);
  pose.position.x = 7.0f;
  pose.dirty = true;
  world::UpdateTransforms(world, 8, false);
  const auto &result = world.Get<ecs::WorldTransformComponent>(child);
  CHECK(result.world[3].x == doctest::Approx(9.0f));
  CHECK(result.prev_world[3].x == doctest::Approx(3.0f));
}

TEST_CASE("World hierarchy: adding a parent cannot invalidate the child's "
          "component") {
  ecs::World world;
  const auto child = world.Create();
  const auto parent = world.Create();
  world.Add<ecs::HierarchyComponent>(child);
  ecs::detail::WorldAccess::Sparse<ecs::HierarchyComponent>(world).dense.shrink_to_fit();
  REQUIRE(world::TrySetParent(world, child, parent));
  CHECK(world.Get<ecs::HierarchyComponent>(child).parent == parent);
  CHECK(world.Get<ecs::HierarchyComponent>(parent).first_child == child);
}

TEST_CASE("World hierarchy: invalid parenting leaves the existing links intact") {
  ecs::World world;
  const auto parent = world.Create();
  const auto child = world.Create();
  REQUIRE(world::TrySetParent(world, child, parent));
  const auto version = world.Hierarchy().Version();
  CHECK_FALSE(world::TrySetParent(world, child, child));
  CHECK_FALSE(world::TrySetParent(world, parent, child));
  const auto stale = world.Create();
  world.Destroy(stale);
  CHECK_FALSE(world::TrySetParent(world, child, stale));
  CHECK_FALSE(world::TrySetParent(world, stale, parent));
  CHECK(world.Get<ecs::HierarchyComponent>(child).parent == parent);
  CHECK(world.Get<ecs::HierarchyComponent>(parent).first_child == child);
  CHECK(world.Hierarchy().Version() == version);
}

TEST_CASE("World hierarchy: detaching and destroying repair sibling links") {
  ecs::World world;
  const auto parent = world.Create();
  const auto first = world.Create();
  const auto second = world.Create();
  world::SetParent(world, first, parent);
  world::SetParent(world, second, parent);
  REQUIRE(world::TrySetParent(world, second, ecs::InvalidEntity));
  CHECK(world.Get<ecs::HierarchyComponent>(parent).first_child == first);
  CHECK_FALSE(world.Get<ecs::HierarchyComponent>(second).next_sibling.IsValid());
  world::DestroyEntity(world, parent);
  CHECK_FALSE(world.Get<ecs::HierarchyComponent>(first).parent.IsValid());
  CHECK(world.IsValid(first));
  world::DestroyEntity(world, parent);
}

TEST_CASE("World hierarchy: the cache grows with the hierarchy") {
  ecs::World world;
  world::UpdateTransforms(world, 1);
  CHECK(world.Hierarchy().depth_entity_storage.capacity() == 0u);

  const auto root = world.Create();
  for (u32 i = 0u; i < 1000u; ++i)
    world::SetParent(world, world.Create(), root);
  world::UpdateTransforms(world, 2);
  const auto &cache = world.Hierarchy();
  CHECK(cache.depth_entity_storage.size() == 1001u);
  CHECK(cache.parent_storage.size() == 1001u);
}

TEST_CASE("World hierarchy: cyclic sibling links cannot hang or overgrow the rebuild") {
  ecs::World world;
  const auto parent = world.Create();
  const auto a = world.Create();
  const auto b = world.Create();
  world::SetParent(world, a, parent);
  world::SetParent(world, b, parent);
  world.Get<ecs::HierarchyComponent>(a).next_sibling = b;
  world.Get<ecs::HierarchyComponent>(b).next_sibling = a;
  world.Hierarchy().NotifyDirty();

  world::UpdateTransforms(world, 1);
  CHECK(world.Hierarchy().depth_entity_storage.size() <= world.EntityCount());
}

TEST_CASE("World hierarchy: shared child / sibling cycle deduplicates depth entries for parallel "
          "propagation") {
  ecs::World world;
  const auto root1 = world.Create();
  const auto root2 = world.Create();
  world.Add<ecs::TransformComponent>(root1);
  world.Add<ecs::WorldTransformComponent>(root1);
  world.Add<ecs::TransformComponent>(root2);
  world.Add<ecs::WorldTransformComponent>(root2);

  /* Create >= 300 children so PropagateWorldTransforms enters the ParallelFor path (>= 256). */
  ecs::Entity shared_child = ecs::InvalidEntity;
  for (u32 i = 0u; i < 300u; ++i) {
    const auto c = world.Create();
    world.Add<ecs::TransformComponent>(c).position = {static_cast<f32>(i), 0.0f, 0.0f};
    world.Add<ecs::WorldTransformComponent>(c);
    world::SetParent(world, c, root1);
    if (i == 0u)
      shared_child = c;
  }

  /* Corrupt root2 to also point at shared_child, creating a dual-parented duplicate at depth 1. */
  world.Add<ecs::HierarchyComponent>(root2).first_child = shared_child;
  world.Hierarchy().NotifyDirty();

  world::UpdateTransforms(world, 1);

  const auto &storage = world.Hierarchy().depth_entity_storage;
  u32 occurrences = 0u;
  for (const ecs::Entity e : storage) {
    if (e == shared_child)
      ++occurrences;
  }
  CHECK(occurrences == 1u);
}
