#include <doctest.h>

#include <cmath>
#include <cstring>
#include <vector>

#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/transforms.hpp>
#include <mosaic/ecs/world_hierarchy.hpp>
#include <mosaic/ecs/world_origin.hpp>

using namespace mosaic;

namespace {

[[nodiscard]] bool SameBits(const glm::mat4 &a, const glm::mat4 &b) {
  return std::memcmp(&a, &b, sizeof(a)) == 0;
}

} /* namespace */

TEST_CASE("ShiftOrigin keeps absolute positions, poses and history of every kind of entity") {
  ecs::World world;
  world.SetOrigin({1000.0, 0.0, 0.0});
  const ecs::Entity root = world.Create();
  ecs::AddTransform(world, root).position = {5000.25f, 10.0f, -3000.5f};
  world.Get<ecs::TransformComponent>(root).rotation =
      glm::angleAxis(0.7f, glm::vec3{0.0f, 1.0f, 0.0f});
  const ecs::Entity child = world.Create();
  ecs::AddTransform(world, child).position = {1.0f, 2.0f, 3.0f};
  world::SetParent(world, child, root);
  const ecs::Entity matrix = world.Create();
  auto &by_matrix = ecs::AddTransform(world, matrix);
  by_matrix.use_local_matrix = true;
  by_matrix.local_matrix[3] = {5010.0f, 0.0f, -3000.0f, 1.0f};
  const ecs::Entity plain = world.Create();
  world::UpdateTransforms(world, 1u);
  world::UpdateTransforms(world, 2u);

  const auto absolute = [&](ecs::Entity entity) {
    return world::ToAbsolute(world, world.GetConst<ecs::WorldTransformComponent>(entity).world[3]);
  };
  const glm::dvec3 root_before = absolute(root);
  const glm::dvec3 child_before = absolute(child);
  const glm::dvec3 matrix_before = absolute(matrix);

  world.AdvanceTick();
  const u32 tick = world.CurrentTick();
  world::ShiftOrigin(world, {4000.0f, 0.0f, -3000.0f});
  CHECK(world.Origin() == glm::dvec3(5000.0, 0.0, -3000.0));

  /* The matrices are right without an update, and an update has nothing to do. */
  const glm::mat4 child_shifted = world.GetConst<ecs::WorldTransformComponent>(child).world;
  CHECK(glm::length(absolute(root) - root_before) == doctest::Approx(0.0));
  CHECK(glm::length(absolute(child) - child_before) < 1e-3);
  CHECK(glm::length(absolute(matrix) - matrix_before) == doctest::Approx(0.0));
  for (const ecs::Entity entity : {root, child, matrix}) {
    const auto &pose = world.GetConst<ecs::WorldTransformComponent>(entity);
    CHECK(glm::length(glm::vec3(pose.world[3] - pose.prev_world[3])) == doctest::Approx(0.0f));
  }
  world::UpdateTransforms(world, 3u);
  CHECK(SameBits(world.GetConst<ecs::WorldTransformComponent>(child).world, child_shifted));
  CHECK_FALSE(world.IsChanged<ecs::TransformComponent>(root, tick - 1u));
  CHECK_FALSE(world.IsChanged<ecs::WorldTransformComponent>(child, tick - 1u));
  CHECK(world.IsValid(plain));

  /* The child hangs on its parent, not on the origin. */
  CHECK(world.GetConst<ecs::TransformComponent>(child).position == glm::vec3(1.0f, 2.0f, 3.0f));
  world.Get<ecs::TransformComponent>(root).position.x += 1.0f;
  world.Get<ecs::TransformComponent>(root).dirty = true;
  world::UpdateTransforms(world, 4u);
  CHECK(absolute(child).x == doctest::Approx(child_before.x + 1.0));
}

TEST_CASE("Moving the origin makes small steps possible far from where a world began") {
  const glm::dvec3 start(100'000.0, 0.0, 100'000.0);
  constexpr f32 kStep = 0.001f; /* 6 cm/s at 60 steps per second */
  const auto walk = [&](bool shift) {
    ecs::World world;
    const ecs::Entity walker = world.Create();
    ecs::AddTransform(world, walker).position = glm::vec3(start);
    if (shift)
      world::ShiftOrigin(world, world.GetConst<ecs::TransformComponent>(walker).position);
    for (u32 i = 0u; i < 1000u; ++i)
      world.Get<ecs::TransformComponent>(walker).position.x += kStep;
    return world::ToAbsolute(world, world.GetConst<ecs::TransformComponent>(walker).position).x -
           start.x;
  };
  CHECK(walk(false) == doctest::Approx(0.0)); /* every step is rounded away */
  CHECK(walk(true) == doctest::Approx(1.0).epsilon(0.001));
}
