#include <doctest.h>

#include <mosaic/anim_physics/ground.hpp>
#include <mosaic/anim_physics/ragdoll.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/ecs/world_hierarchy.hpp>
#include <mosaic/physics/components.hpp>
#include <mosaic/physics/scene.hpp>

#include <glm/glm.hpp>

/* What foot placement and ragdolls take for the ground in a physics scene. */

using namespace mosaic;

namespace {

struct Level {
  ecs::World world;
  physics::Scene scene;

  Level() { REQUIRE(scene.Initialize(256u, 1).has_value()); }

  ecs::Entity Box(const glm::vec3 &center, const glm::vec3 &half_extents,
                  ecs::MotionType motion = ecs::MotionType::Static) {
    const ecs::Entity entity = world.Create();
    ecs::AddTransform(world, entity).position = center;
    world.Add<ecs::ColliderComponent>(entity).half_extents = half_extents;
    world.Add<ecs::RigidbodyComponent>(entity).motion_type = motion;
    return entity;
  }

  /* A character whose origin is at its feet. */
  ecs::Entity Character(const glm::vec3 &feet) {
    const ecs::Entity entity = world.Create();
    ecs::AddTransform(world, entity).position = feet;
    world.Add<ecs::CharacterControllerComponent>(entity).offset = {0.0f, 0.9f, 0.0f};
    return entity;
  }

  void Step(int steps = 1) {
    for (int i = 0; i < steps; ++i)
      scene.StepFixed(world, 1.0f / 60.0f);
  }

  [[nodiscard]] bool Cast(ecs::Entity character, const glm::vec3 &origin, f32 distance,
                          animation::GroundHit &hit) const {
    return anim_physics::CastToGround(scene, world, character, origin, distance, hit);
  }

  [[nodiscard]] bool Query(ecs::Entity character, const glm::vec3 &origin, f32 distance,
                           animation::GroundHit &hit) const {
    const animation::GroundQuery query = anim_physics::MakeGroundQuery(scene);
    return query.cast(query.context, world, character, origin, distance, hit);
  }
};

} /* namespace */

TEST_SUITE("GroundQuery") {
  TEST_CASE("The floor is found within the distance only") {
    Level level;
    level.Box({0.0f, -0.5f, 0.0f}, {5.0f, 0.5f, 5.0f});
    level.Step();

    animation::GroundHit hit;
    REQUIRE(level.Cast(ecs::InvalidEntity, {1.0f, 0.5f, 2.0f}, 1.0f, hit));
    CHECK(hit.point.x == doctest::Approx(1.0f));
    CHECK(hit.point.y == doctest::Approx(0.0f).epsilon(0.001));
    CHECK(hit.point.z == doctest::Approx(2.0f));
    CHECK(hit.normal.y == doctest::Approx(1.0f));

    CHECK_FALSE(level.Cast(ecs::InvalidEntity, {1.0f, 0.5f, 2.0f}, 0.4f, hit));
    CHECK_FALSE(level.Cast(ecs::InvalidEntity, {9.0f, 0.5f, 2.0f}, 1.0f, hit));
  }

  TEST_CASE("A character does not stand on itself, whether its mesh is on it or below it") {
    Level level;
    level.Box({0.0f, -0.5f, 0.0f}, {5.0f, 0.5f, 5.0f});
    const ecs::Entity character = level.Character({0.0f, 0.0f, 0.0f});
    const ecs::Entity mesh = level.world.Create();
    ecs::AddTransform(level.world, mesh);
    world::SetParent(level.world, mesh, character);
    level.Step(5);
    REQUIRE(level.world.Get<ecs::CharacterControllerComponent>(character).grounded);

    animation::GroundHit hit;
    const glm::vec3 above(0.0f, 2.5f, 0.0f);
    REQUIRE(level.Query(ecs::InvalidEntity, above, 4.0f, hit));
    CHECK(hit.point.y > 1.0f); /* the capsule, for anybody else */
    for (const ecs::Entity asking : {character, mesh}) {
      REQUIRE(level.Query(asking, above, 4.0f, hit));
      CHECK(hit.point.y == doctest::Approx(0.0f).epsilon(0.001));
    }
  }

  TEST_CASE("The body of a character without a controller is left out too") {
    Level level;
    level.Box({0.0f, -0.5f, 0.0f}, {5.0f, 0.5f, 5.0f});
    const ecs::Entity guard =
        level.Box({0.0f, 1.0f, 0.0f}, {0.3f, 0.9f, 0.3f}, ecs::MotionType::Kinematic);
    level.Step();

    animation::GroundHit hit;
    REQUIRE(level.Query(guard, {0.0f, 2.5f, 0.0f}, 4.0f, hit));
    CHECK(hit.point.y == doctest::Approx(0.0f).epsilon(0.001));
  }

  TEST_CASE("A trigger is no ground") {
    Level level;
    level.Box({0.0f, -0.5f, 0.0f}, {5.0f, 0.5f, 5.0f});
    const ecs::Entity zone = level.Box({0.0f, 0.2f, 0.0f}, {1.0f, 0.2f, 1.0f});
    level.world.Get<ecs::ColliderComponent>(zone).is_trigger = true;
    level.Step();

    animation::GroundHit hit;
    REQUIRE(level.Cast(ecs::InvalidEntity, {0.0f, 1.0f, 0.0f}, 2.0f, hit));
    CHECK(hit.point.y == doctest::Approx(0.0f).epsilon(0.001));
  }

  TEST_CASE("A foot inside a wall finds the floor under the wall") {
    Level level;
    level.Box({0.0f, -0.5f, 0.0f}, {5.0f, 0.5f, 5.0f});
    level.Box({0.0f, 1.6f, 0.0f}, {0.5f, 1.5f, 0.5f});
    level.Step();

    animation::GroundHit hit;
    REQUIRE(level.Cast(ecs::InvalidEntity, {0.0f, 0.5f, 0.0f}, 1.0f, hit));
    CHECK(hit.point.y == doctest::Approx(0.0f).epsilon(0.001));
  }

  TEST_CASE("Feet find no ground while the character is in the air") {
    Level level;
    level.Box({0.0f, -0.5f, 0.0f}, {5.0f, 0.5f, 5.0f});
    const ecs::Entity character = level.Character({0.0f, 1.0f, 0.0f});
    level.Step(2);
    REQUIRE_FALSE(level.world.Get<ecs::CharacterControllerComponent>(character).grounded);

    animation::GroundHit hit;
    CHECK_FALSE(level.Query(character, {0.0f, 1.0f, 0.0f}, 3.0f, hit));
    CHECK(level.Cast(character, {0.0f, 1.0f, 0.0f}, 3.0f, hit));
    level.Step(60);
    CHECK(level.Query(character, {0.0f, 0.5f, 0.0f}, 1.0f, hit));
  }

  TEST_CASE("Feet do not stand on ragdolls, however many lie there") {
    Level level;
    level.Box({0.0f, -0.5f, 0.0f}, {5.0f, 0.5f, 5.0f});
    for (int i = 0; i < 20; ++i) {
      const ecs::Entity part =
          level.Box({0.0f, 0.1f + 0.1f * static_cast<f32>(i), 0.0f}, {0.3f, 0.04f, 0.3f});
      level.world.Add<ecs::RagdollPartComponent>(part);
    }
    level.Step();

    animation::GroundHit hit;
    REQUIRE(level.Cast(ecs::InvalidEntity, {0.0f, 3.0f, 0.0f}, 4.0f, hit));
    CHECK(hit.point.y == doctest::Approx(0.0f).epsilon(0.001));
  }
}
