#include <vector>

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
  world::UpdateTransforms(world, 8);
  pose.position.x = 7.0f;
  world::UpdateTransforms(world, 8, false);
  const auto &result = world.Get<ecs::WorldTransformComponent>(child);
  CHECK(result.world[3].x == doctest::Approx(9.0f));
  CHECK(result.prev_world[3].x == doctest::Approx(3.0f));
}

TEST_CASE("World transforms: a plain write moves the entity and its children") {
  ecs::World world;
  const auto parent = world.Create();
  const auto child = world.Create();
  const auto other = world.Create();
  for (const auto e : {parent, child, other})
    ecs::AddTransform(world, e);
  world::SetParent(world, child, parent);
  const auto world_x = [&](ecs::Entity e) {
    return world.Get<ecs::WorldTransformComponent>(e).world[3].x;
  };
  world::UpdateTransforms(world, 1);

  /* A pointer kept from before the update leaves no change tick. */
  auto *kept = world.TryGetUnmarked<ecs::TransformComponent>(parent);
  REQUIRE(kept != nullptr);
  kept->position.x = 2.0f;
  world::UpdateTransforms(world, 2);
  CHECK(world_x(parent) == doctest::Approx(2.0f));
  CHECK(world_x(child) == doctest::Approx(2.0f));
  CHECK(world_x(other) == doctest::Approx(0.0f));

  kept->local_matrix[3].x = 7.0f;
  world::UpdateTransforms(world, 3);
  CHECK(world_x(parent) == doctest::Approx(2.0f));
  kept->use_local_matrix = true;
  world::UpdateTransforms(world, 4);
  CHECK(world_x(child) == doctest::Approx(7.0f));

  world.Get<ecs::TransformComponent>(other).position.x = 1.0f;
  world::UpdateTransforms(world, 5);
  world::SetParent(world, child, other);
  world::UpdateTransforms(world, 6);
  CHECK(world_x(child) == doctest::Approx(1.0f));
  world::SetParent(world, child, ecs::InvalidEntity);
  world::UpdateTransforms(world, 7);
  CHECK(world_x(child) == doctest::Approx(0.0f));
}

TEST_CASE("World transforms: children of a parent that lost its transform use their local pose") {
  ecs::World world;
  const auto parent = world.Create();
  const auto child = world.Create();
  const auto grandchild = world.Create();
  for (const auto e : {parent, child, grandchild})
    ecs::AddTransform(world, e).position.x = 1.0f;
  world.Get<ecs::TransformComponent>(parent).position.x = 5.0f;
  world::SetParent(world, child, parent);
  world::SetParent(world, grandchild, child);
  const auto world_x = [&](ecs::Entity e) {
    return world.Get<ecs::WorldTransformComponent>(e).world[3].x;
  };
  world::UpdateTransforms(world, 1);
  REQUIRE(world_x(child) == doctest::Approx(6.0f));
  REQUIRE(world_x(grandchild) == doctest::Approx(7.0f));

  world.Remove<ecs::TransformComponent>(parent);
  world.Remove<ecs::WorldTransformComponent>(parent);
  world::UpdateTransforms(world, 2);
  CHECK(world_x(child) == doctest::Approx(1.0f));
  CHECK(world_x(grandchild) == doctest::Approx(2.0f));

  /* Only once: nothing moves after that. */
  world::UpdateTransforms(world, 3);
  CHECK(world.Get<ecs::WorldTransformComponent>(child).last_update_frame == 2u);

  ecs::AddTransform(world, parent).position.x = 3.0f;
  world::UpdateTransforms(world, 4);
  CHECK(world_x(child) == doctest::Approx(4.0f));
  CHECK(world_x(grandchild) == doctest::Approx(5.0f));
}

TEST_CASE("World transforms: an entity without TransformComponent follows a new parent") {
  ecs::World world;
  const auto first = world.Create();
  const auto second = world.Create();
  const auto child = world.Create();
  ecs::AddTransform(world, first).position.x = 2.0f;
  ecs::AddTransform(world, second).position.x = 8.0f;
  world.Add<ecs::WorldTransformComponent>(child);
  world::SetParent(world, child, first);
  const auto &computed = world.Get<ecs::WorldTransformComponent>(child);
  world::UpdateTransforms(world, 1);
  REQUIRE(computed.world[3].x == doctest::Approx(2.0f));

  world::SetParent(world, child, second);
  world::UpdateTransforms(world, 2);
  CHECK(computed.world[3].x == doctest::Approx(8.0f));
  world::UpdateTransforms(world, 3);
  CHECK(computed.last_update_frame == 2u);

  /* Without a parent nothing computes its matrix, so one that a program wrote stays. */
  const auto root = world.Create();
  world.Add<ecs::WorldTransformComponent>(root).world[3].x = 9.0f;
  world::SetParent(world, child, root);
  world::UpdateTransforms(world, 4);
  CHECK(world.Get<ecs::WorldTransformComponent>(root).world[3].x == doctest::Approx(9.0f));
  CHECK(world.Get<ecs::WorldTransformComponent>(child).world[3].x == doctest::Approx(9.0f));
}

TEST_CASE("World transforms: only the entities that moved are recomputed") {
  ecs::World world;
  std::vector<ecs::Entity> entities;
  for (u32 i = 0u; i < 1000u; ++i) {
    entities.push_back(world.Create());
    ecs::AddTransform(world, entities.back()).position.x = static_cast<f32>(i);
  }
  world::UpdateTransforms(world, 1);
  const auto moved = {entities[0], entities[63], entities[64], entities[700], entities[999]};
  for (const auto e : moved)
    world.Get<ecs::TransformComponent>(e).position.y = 5.0f;
  world::UpdateTransforms(world, 2);

  u32 recomputed = 0u;
  for (auto [e, computed] : world.View<const ecs::WorldTransformComponent>()) {
    CHECK(computed.world[3].x == doctest::Approx(static_cast<f32>(e.index - entities[0].index)));
    recomputed += computed.last_update_frame == 2u ? 1u : 0u;
  }
  CHECK(recomputed == moved.size());
  for (const auto e : moved)
    CHECK(world.Get<ecs::WorldTransformComponent>(e).world[3].y == doctest::Approx(5.0f));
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
