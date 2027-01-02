#include <doctest.h>

#include <mosaic/base/reflect.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/ecs/transforms.hpp>
#include <mosaic/physics/components.hpp>
#include <mosaic/physics/physics_events.hpp>
#include <mosaic/physics/scene.hpp>
#include <mosaic/serialize/component_metadata.hpp>

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

template <typename T> [[nodiscard]] std::vector<std::string_view> ReflectedFieldNames() {
  std::vector<std::string_view> names;
  T instance{};
  mosaic::Reflect<T>::ForEachField(
      instance,
      [&](const char *field_name, auto &, mosaic::FieldHint) { names.emplace_back(field_name); });
  return names;
}

[[nodiscard]] bool ContainsName(const std::vector<std::string_view> &names,
                                std::string_view target) {
  return std::find(names.begin(), names.end(), target) != names.end();
}

} /* namespace */

TEST_SUITE("PhysicsGameplay") {

  TEST_CASE("JointComponent defaults and reflection") {
    static_assert(mosaic::kHasReflect<mosaic::ecs::JointComponent>);

    const mosaic::ecs::JointComponent jc{};
    CHECK(jc.type == mosaic::ecs::JointType::Fixed);
    CHECK_FALSE(jc.connected_entity.IsValid());
    CHECK(jc.anchor_a == glm::vec3(0.0f));
    CHECK(jc.anchor_b == glm::vec3(0.0f));
    CHECK(jc.hinge_axis == glm::vec3(0.0f, 1.0f, 0.0f));
    CHECK_FALSE(jc.enable_limits);
    CHECK(jc.min_limit == doctest::Approx(-3.14159265f));
    CHECK(jc.max_limit == doctest::Approx(3.14159265f));
    CHECK(jc.enabled);

    const auto fields = ReflectedFieldNames<mosaic::ecs::JointComponent>();
    CHECK(ContainsName(fields, "type"));
    CHECK(ContainsName(fields, "connected_entity"));
    CHECK(ContainsName(fields, "anchor_a"));
    CHECK(ContainsName(fields, "anchor_b"));
    CHECK(ContainsName(fields, "hinge_axis"));
    CHECK(ContainsName(fields, "enable_limits"));
    CHECK(ContainsName(fields, "min_limit"));
    CHECK(ContainsName(fields, "max_limit"));
    CHECK(ContainsName(fields, "enabled"));
  }

  TEST_CASE("TriggerEvent defaults and ColliderComponent is_trigger reflection") {
    static_assert(mosaic::kHasReflect<mosaic::ecs::ColliderComponent>);

    const mosaic::ecs::ColliderComponent col{};
    CHECK_FALSE(col.is_trigger);
    const auto fields = ReflectedFieldNames<mosaic::ecs::ColliderComponent>();
    CHECK(ContainsName(fields, "is_trigger"));

    const mosaic::physics::TriggerEvent ev{};
    CHECK_FALSE(ev.trigger_entity.IsValid());
    CHECK_FALSE(ev.other_entity.IsValid());
    CHECK(ev.phase == mosaic::physics::TriggerPhase::Enter);
    CHECK(static_cast<u8>(mosaic::physics::TriggerPhase::Enter) == 0u);
    CHECK(static_cast<u8>(mosaic::physics::TriggerPhase::Stay) == 1u);
    CHECK(static_cast<u8>(mosaic::physics::TriggerPhase::Exit) == 2u);
  }

#if defined(MOSAIC_ENABLE_PHYSICS) && MOSAIC_ENABLE_PHYSICS
  TEST_CASE("Trigger volume emits Enter and Exit as dynamic body falls through") {
    mosaic::physics::Scene scene;
    REQUIRE(scene.Initialize(128u, 1));

    mosaic::ecs::World world;

    const mosaic::ecs::Entity sensor = world.Create();
    {
      auto &tr = mosaic::ecs::AddTransform(world, sensor);
      tr.position = glm::vec3(0.0f, 5.0f, 0.0f);
      auto &col = world.Add<mosaic::ecs::ColliderComponent>(sensor);
      col.shape = mosaic::ecs::ColliderShape::Box;
      col.half_extents = glm::vec3(2.0f, 1.0f, 2.0f);
      col.is_trigger = true;
      auto &rb = world.Add<mosaic::ecs::RigidbodyComponent>(sensor);
      rb.motion_type = mosaic::ecs::MotionType::Static;
    }

    const mosaic::ecs::Entity mover = world.Create();
    {
      auto &tr = mosaic::ecs::AddTransform(world, mover);
      tr.position = glm::vec3(0.0f, 8.0f, 0.0f);
      auto &col = world.Add<mosaic::ecs::ColliderComponent>(mover);
      col.shape = mosaic::ecs::ColliderShape::Box;
      col.half_extents = glm::vec3(0.4f, 0.4f, 0.4f);
      auto &rb = world.Add<mosaic::ecs::RigidbodyComponent>(mover);
      rb.motion_type = mosaic::ecs::MotionType::Dynamic;
      rb.mass = 1.0f;
      rb.gravity_factor = 1.0f;
    }

    mosaic::world::UpdateTransforms(world, 1u);

    bool saw_enter = false;
    bool saw_stay = false;
    bool saw_exit = false;
    constexpr f32 kDt = 1.0f / 60.0f;
    for (int step = 0; step < 120; ++step) {
      scene.StepSimulation(world, kDt, 1);
      for (const mosaic::physics::TriggerEvent &ev : scene.TriggerEvents()) {
        if (ev.trigger_entity == sensor && ev.other_entity == mover) {
          if (ev.phase == mosaic::physics::TriggerPhase::Enter)
            saw_enter = true;
          else if (ev.phase == mosaic::physics::TriggerPhase::Stay)
            saw_stay = true;
          else if (ev.phase == mosaic::physics::TriggerPhase::Exit)
            saw_exit = true;
        }
      }
    }

    CHECK(saw_enter);
    CHECK(saw_stay);
    CHECK(saw_exit);
    CHECK(world.Get<mosaic::ecs::TransformComponent>(mover).position.y < 2.0f);

    scene.Shutdown();
  }

  TEST_CASE("RayCastAll returns multiple stacked hits sorted closest-first") {
    mosaic::physics::Scene scene;
    REQUIRE(scene.Initialize(128u, 1));

    mosaic::ecs::World world;
    auto spawn_box = [&](f32 y) {
      const mosaic::ecs::Entity e = world.Create();
      auto &tr = mosaic::ecs::AddTransform(world, e);
      tr.position = glm::vec3(0.0f, y, 0.0f);
      auto &col = world.Add<mosaic::ecs::ColliderComponent>(e);
      col.shape = mosaic::ecs::ColliderShape::Box;
      col.half_extents = glm::vec3(1.0f, 0.5f, 1.0f);
      auto &rb = world.Add<mosaic::ecs::RigidbodyComponent>(e);
      rb.motion_type = mosaic::ecs::MotionType::Static;
      return e;
    };

    const mosaic::ecs::Entity bot = spawn_box(2.0f);
    const mosaic::ecs::Entity mid = spawn_box(6.0f);
    const mosaic::ecs::Entity top = spawn_box(10.0f);
    mosaic::world::UpdateTransforms(world, 1u);

    scene.StepSimulation(world, 1.0f / 60.0f, 1);

    std::array<mosaic::physics::RayHit, 8> hits{};
    const u32 count =
        scene.RayCastAll(glm::vec3(0.0f, 15.0f, 0.0f), glm::vec3(0.0f, -1.0f, 0.0f), 20.0f, hits);
    REQUIRE(count == 3u);
    CHECK(hits[0].entity == top);
    CHECK(hits[1].entity == mid);
    CHECK(hits[2].entity == bot);
    CHECK(hits[0].distance < hits[1].distance);
    CHECK(hits[1].distance < hits[2].distance);

    scene.Shutdown();
  }

  TEST_CASE("OverlapBox detects bodies inside an oriented box and excludes outside") {
    mosaic::physics::Scene scene;
    REQUIRE(scene.Initialize(128u, 1));

    mosaic::ecs::World world;
    auto spawn_sphere = [&](const glm::vec3 &pos) {
      const mosaic::ecs::Entity e = world.Create();
      auto &tr = mosaic::ecs::AddTransform(world, e);
      tr.position = pos;
      auto &col = world.Add<mosaic::ecs::ColliderComponent>(e);
      col.shape = mosaic::ecs::ColliderShape::Sphere;
      col.radius = 0.25f;
      auto &rb = world.Add<mosaic::ecs::RigidbodyComponent>(e);
      rb.motion_type = mosaic::ecs::MotionType::Static;
      return e;
    };

    /* Box centered at origin, long along local X (half_extent = 4, 1, 0.5),
       rotated 45 deg around Y so local X aligns with (+1, 0, -1). */
    const f32 diag = 2.5f * 0.70710678f;
    const mosaic::ecs::Entity inside_center = spawn_sphere(glm::vec3(0.0f, 0.0f, 0.0f));
    const mosaic::ecs::Entity inside_diag = spawn_sphere(glm::vec3(diag, 0.0f, -diag));
    const mosaic::ecs::Entity outside_axis = spawn_sphere(glm::vec3(3.0f, 0.0f, 0.0f));
    mosaic::world::UpdateTransforms(world, 1u);

    scene.StepSimulation(world, 1.0f / 60.0f, 1);

    const glm::quat rot = glm::angleAxis(glm::radians(45.0f), glm::vec3(0.0f, 1.0f, 0.0f));
    std::array<mosaic::ecs::Entity, 8> found{};
    const u32 count = scene.OverlapBox(glm::vec3(0.0f), glm::vec3(4.0f, 1.0f, 0.5f), rot, found);
    REQUIRE(count == 2u);

    bool has_center = false;
    bool has_diag = false;
    bool has_outside = false;
    for (u32 i = 0u; i < count; ++i) {
      if (found[i] == inside_center)
        has_center = true;
      if (found[i] == inside_diag)
        has_diag = true;
      if (found[i] == outside_axis)
        has_outside = true;
    }
    CHECK(has_center);
    CHECK(has_diag);
    CHECK_FALSE(has_outside);

    scene.Shutdown();
  }

  TEST_CASE("JointComponent constrains dynamic bodies for Distance, Fixed, and Hinge") {
    mosaic::physics::Scene scene;
    REQUIRE(scene.Initialize(128u, 1));

    mosaic::ecs::World world;

    /* 1. Distance joint to world anchor (0, 10, 0) with max_limit = 2.0 m. */
    const mosaic::ecs::Entity dist_body = world.Create();
    {
      auto &tr = mosaic::ecs::AddTransform(world, dist_body);
      tr.position = glm::vec3(0.0f, 9.0f, 0.0f);
      auto &col = world.Add<mosaic::ecs::ColliderComponent>(dist_body);
      col.shape = mosaic::ecs::ColliderShape::Sphere;
      col.radius = 0.3f;
      auto &rb = world.Add<mosaic::ecs::RigidbodyComponent>(dist_body);
      rb.motion_type = mosaic::ecs::MotionType::Dynamic;
      rb.mass = 1.0f;
      auto &jc = world.Add<mosaic::ecs::JointComponent>(dist_body);
      jc.type = mosaic::ecs::JointType::Distance;
      jc.connected_entity = mosaic::ecs::InvalidEntity;
      jc.anchor_a = glm::vec3(0.0f);
      jc.anchor_b = glm::vec3(0.0f, 10.0f, 0.0f);
      jc.enable_limits = true;
      jc.min_limit = 0.0f;
      jc.max_limit = 2.0f;
    }

    /* 2. Fixed joint welding a dynamic body to world anchor (5, 10, 0). */
    const mosaic::ecs::Entity fixed_body = world.Create();
    {
      auto &tr = mosaic::ecs::AddTransform(world, fixed_body);
      tr.position = glm::vec3(5.0f, 10.0f, 0.0f);
      auto &col = world.Add<mosaic::ecs::ColliderComponent>(fixed_body);
      col.shape = mosaic::ecs::ColliderShape::Box;
      col.half_extents = glm::vec3(0.3f);
      auto &rb = world.Add<mosaic::ecs::RigidbodyComponent>(fixed_body);
      rb.motion_type = mosaic::ecs::MotionType::Dynamic;
      rb.mass = 1.0f;
      auto &jc = world.Add<mosaic::ecs::JointComponent>(fixed_body);
      jc.type = mosaic::ecs::JointType::Fixed;
      jc.connected_entity = mosaic::ecs::InvalidEntity;
      jc.anchor_a = glm::vec3(0.0f);
      jc.anchor_b = glm::vec3(5.0f, 10.0f, 0.0f);
    }

    /* 3. Hinge joint anchored to world at (10, 10, 0) with Z axis. */
    const mosaic::ecs::Entity hinge_body = world.Create();
    {
      auto &tr = mosaic::ecs::AddTransform(world, hinge_body);
      tr.position = glm::vec3(10.0f, 10.0f, 0.0f);
      auto &col = world.Add<mosaic::ecs::ColliderComponent>(hinge_body);
      col.shape = mosaic::ecs::ColliderShape::Box;
      col.half_extents = glm::vec3(0.5f, 0.1f, 0.1f);
      auto &rb = world.Add<mosaic::ecs::RigidbodyComponent>(hinge_body);
      rb.motion_type = mosaic::ecs::MotionType::Dynamic;
      rb.mass = 1.0f;
      auto &jc = world.Add<mosaic::ecs::JointComponent>(hinge_body);
      jc.type = mosaic::ecs::JointType::Hinge;
      jc.connected_entity = mosaic::ecs::InvalidEntity;
      jc.anchor_a = glm::vec3(0.0f);
      jc.anchor_b = glm::vec3(10.0f, 10.0f, 0.0f);
      jc.hinge_axis = glm::vec3(0.0f, 0.0f, 1.0f);
      jc.enable_limits = true;
      jc.min_limit = -0.5f;
      jc.max_limit = 0.5f;
    }

    mosaic::world::UpdateTransforms(world, 1u);

    constexpr f32 kDt = 1.0f / 60.0f;
    for (int step = 0; step < 60; ++step) {
      scene.StepSimulation(world, kDt, 1);
    }

    const glm::vec3 dist_pos = world.Get<mosaic::ecs::TransformComponent>(dist_body).position;
    CHECK(glm::length(dist_pos - glm::vec3(0.0f, 10.0f, 0.0f)) <= 2.15f);

    const glm::vec3 fixed_pos = world.Get<mosaic::ecs::TransformComponent>(fixed_body).position;
    CHECK(glm::length(fixed_pos - glm::vec3(5.0f, 10.0f, 0.0f)) <= 0.1f);

    const glm::vec3 hinge_pos = world.Get<mosaic::ecs::TransformComponent>(hinge_body).position;
    CHECK(glm::length(hinge_pos - glm::vec3(10.0f, 10.0f, 0.0f)) <= 0.1f);

    /* Disabling a joint releases the body to fall freely. */
    world.Get<mosaic::ecs::JointComponent>(fixed_body).enabled = false;
    for (int step = 0; step < 30; ++step) {
      scene.StepSimulation(world, kDt, 1);
    }
    CHECK(world.Get<mosaic::ecs::TransformComponent>(fixed_body).position.y < 9.5f);

    scene.ResetWorld(world);
    scene.Shutdown();
  }

  TEST_CASE("AddForce, AddTorque, SetAngularVelocity, and AngularVelocity") {
    mosaic::physics::Scene scene;
    REQUIRE(scene.Initialize(128u, 1));

    mosaic::ecs::World world;
    const mosaic::ecs::Entity body = world.Create();
    {
      auto &tr = mosaic::ecs::AddTransform(world, body);
      tr.position = glm::vec3(0.0f, 2.0f, 0.0f);
      auto &col = world.Add<mosaic::ecs::ColliderComponent>(body);
      col.shape = mosaic::ecs::ColliderShape::Box;
      col.half_extents = glm::vec3(0.5f);
      auto &rb = world.Add<mosaic::ecs::RigidbodyComponent>(body);
      rb.motion_type = mosaic::ecs::MotionType::Dynamic;
      rb.mass = 2.0f;
      rb.gravity_factor = 0.0f;
    }
    mosaic::world::UpdateTransforms(world, 1u);

    constexpr f32 kDt = 1.0f / 60.0f;
    scene.StepSimulation(world, kDt, 1);

    scene.AddForce(world, body, glm::vec3(20.0f, 0.0f, 0.0f));
    scene.StepSimulation(world, kDt, 1);
    CHECK(scene.LinearVelocity(world, body).x > 0.05f);

    scene.SetAngularVelocity(world, body, glm::vec3(0.0f, 3.0f, 0.0f));
    const glm::vec3 omega = scene.AngularVelocity(world, body);
    CHECK(omega.x == doctest::Approx(0.0f).epsilon(0.01f));
    CHECK(omega.y == doctest::Approx(3.0f).epsilon(0.01f));
    CHECK(omega.z == doctest::Approx(0.0f).epsilon(0.01f));

    scene.AddTorque(world, body, glm::vec3(0.0f, 0.0f, 15.0f));
    scene.StepSimulation(world, kDt, 1);
    CHECK(scene.AngularVelocity(world, body).z > 0.05f);

    scene.Shutdown();
  }
  TEST_CASE("SweepSphere, OverlapSphere, and OverlapBox honor QueryFilter") {
    mosaic::physics::Scene scene;
    REQUIRE(scene.Initialize(128u, 1));

    mosaic::ecs::World world;

    auto spawn_box = [&](const glm::vec3 &pos, bool is_trigger, u8 layer) {
      const mosaic::ecs::Entity e = world.Create();
      auto &tr = mosaic::ecs::AddTransform(world, e);
      tr.position = pos;
      auto &col = world.Add<mosaic::ecs::ColliderComponent>(e);
      col.shape = mosaic::ecs::ColliderShape::Box;
      col.half_extents = glm::vec3(0.5f);
      col.is_trigger = is_trigger;
      col.layer = layer;
      auto &rb = world.Add<mosaic::ecs::RigidbodyComponent>(e);
      rb.motion_type = mosaic::ecs::MotionType::Static;
      return e;
    };

    const mosaic::ecs::Entity sensor_body = spawn_box(glm::vec3(0.0f, 0.0f, 0.0f), true, 0u);
    const mosaic::ecs::Entity solid_a = spawn_box(glm::vec3(3.0f, 0.0f, 0.0f), false, 0u);
    const mosaic::ecs::Entity solid_b = spawn_box(glm::vec3(6.0f, 0.0f, 0.0f), false, 2u);
    mosaic::world::UpdateTransforms(world, 1u);

    scene.StepSimulation(world, 1.0f / 60.0f, 1);

    /* SweepSphere: default excludes sensors, opt-in includes sensors,
       ignore_entity skips target, and layer_mask filters by object layer. */
    {
      mosaic::physics::RayHit hit{};
      REQUIRE(scene.SweepSphere(glm::vec3(-3.0f, 0.0f, 0.0f), 0.4f, glm::vec3(1.0f, 0.0f, 0.0f),
                                12.0f, hit, mosaic::physics::QueryFilter{}));
      CHECK(hit.entity == solid_a);

      mosaic::physics::QueryFilter with_sensors{};
      with_sensors.include_sensors = true;
      REQUIRE(scene.SweepSphere(glm::vec3(-3.0f, 0.0f, 0.0f), 0.4f, glm::vec3(1.0f, 0.0f, 0.0f),
                                12.0f, hit, with_sensors));
      CHECK(hit.entity == sensor_body);

      mosaic::physics::QueryFilter ignore_a{};
      ignore_a.ignore_entity = solid_a;
      REQUIRE(scene.SweepSphere(glm::vec3(-3.0f, 0.0f, 0.0f), 0.4f, glm::vec3(1.0f, 0.0f, 0.0f),
                                12.0f, hit, ignore_a));
      CHECK(hit.entity == solid_b);

      mosaic::physics::QueryFilter only_layer2{};
      only_layer2.layer_mask = (1u << 2u);
      REQUIRE(scene.SweepSphere(glm::vec3(-3.0f, 0.0f, 0.0f), 0.4f, glm::vec3(1.0f, 0.0f, 0.0f),
                                12.0f, hit, only_layer2));
      CHECK(hit.entity == solid_b);
    }

    auto has_entity = [](std::span<const mosaic::ecs::Entity> list, u32 count,
                         mosaic::ecs::Entity target) {
      for (u32 i = 0u; i < count; ++i) {
        if (list[i] == target)
          return true;
      }
      return false;
    };

    /* OverlapSphere */
    {
      std::array<mosaic::ecs::Entity, 8> found{};
      const glm::vec3 center(3.0f, 0.0f, 0.0f);
      const f32 radius = 4.5f;

      u32 count = scene.OverlapSphere(center, radius, found, mosaic::physics::QueryFilter{});
      CHECK(count == 2u);
      CHECK_FALSE(has_entity(found, count, sensor_body));
      CHECK(has_entity(found, count, solid_a));
      CHECK(has_entity(found, count, solid_b));

      mosaic::physics::QueryFilter with_sensors{};
      with_sensors.include_sensors = true;
      count = scene.OverlapSphere(center, radius, found, with_sensors);
      CHECK(count == 3u);
      CHECK(has_entity(found, count, sensor_body));
      CHECK(has_entity(found, count, solid_a));
      CHECK(has_entity(found, count, solid_b));

      mosaic::physics::QueryFilter ignore_a{};
      ignore_a.ignore_entity = solid_a;
      count = scene.OverlapSphere(center, radius, found, ignore_a);
      CHECK(count == 1u);
      CHECK(has_entity(found, count, solid_b));

      mosaic::physics::QueryFilter only_layer2{};
      only_layer2.layer_mask = (1u << 2u);
      count = scene.OverlapSphere(center, radius, found, only_layer2);
      CHECK(count == 1u);
      CHECK(has_entity(found, count, solid_b));
    }

    /* OverlapBox */
    {
      std::array<mosaic::ecs::Entity, 8> found{};
      const glm::vec3 center(3.0f, 0.0f, 0.0f);
      const glm::vec3 half_extents(5.0f, 1.0f, 1.0f);
      const glm::quat ident(1.0f, 0.0f, 0.0f, 0.0f);

      u32 count =
          scene.OverlapBox(center, half_extents, ident, found, mosaic::physics::QueryFilter{});
      CHECK(count == 2u);
      CHECK_FALSE(has_entity(found, count, sensor_body));
      CHECK(has_entity(found, count, solid_a));
      CHECK(has_entity(found, count, solid_b));

      mosaic::physics::QueryFilter with_sensors{};
      with_sensors.include_sensors = true;
      count = scene.OverlapBox(center, half_extents, ident, found, with_sensors);
      CHECK(count == 3u);
      CHECK(has_entity(found, count, sensor_body));

      mosaic::physics::QueryFilter ignore_b{};
      ignore_b.ignore_entity = solid_b;
      count = scene.OverlapBox(center, half_extents, ident, found, ignore_b);
      CHECK(count == 1u);
      CHECK(has_entity(found, count, solid_a));

      mosaic::physics::QueryFilter only_layer2{};
      only_layer2.layer_mask = (1u << 2u);
      count = scene.OverlapBox(center, half_extents, ident, found, only_layer2);
      CHECK(count == 1u);
      CHECK(has_entity(found, count, solid_b));
    }

    scene.Shutdown();
  }

  TEST_CASE("StepFixed deterministic mode produces bit-identical transforms across worlds") {
    struct BodyPose {
      glm::vec3 pos{};
      glm::quat rot{};
    };

    auto run_deterministic_world = []() {
      mosaic::physics::Scene scene;
      REQUIRE(scene.Initialize(256u, 4));

      mosaic::ecs::World world;

      const mosaic::ecs::Entity floor_ent = world.Create();
      {
        auto &tr = mosaic::ecs::AddTransform(world, floor_ent);
        tr.position = glm::vec3(0.0f, -0.5f, 0.0f);
        auto &col = world.Add<mosaic::ecs::ColliderComponent>(floor_ent);
        col.shape = mosaic::ecs::ColliderShape::Box;
        col.half_extents = glm::vec3(20.0f, 0.5f, 20.0f);
        auto &rb = world.Add<mosaic::ecs::RigidbodyComponent>(floor_ent);
        rb.motion_type = mosaic::ecs::MotionType::Static;
      }

      std::vector<mosaic::ecs::Entity> bodies;
      bodies.reserve(8u);
      for (int i = 0; i < 8; ++i) {
        const mosaic::ecs::Entity e = world.Create();
        auto &tr = mosaic::ecs::AddTransform(world, e);
        tr.position = glm::vec3(static_cast<f32>(i % 2) * 0.35f, 1.0f + static_cast<f32>(i) * 1.15f,
                                static_cast<f32>(i % 3) * 0.2f);
        tr.rotation = glm::angleAxis(0.15f * static_cast<f32>(i), glm::vec3(0.0f, 1.0f, 0.0f));
        auto &col = world.Add<mosaic::ecs::ColliderComponent>(e);
        col.shape =
            (i % 2 == 0) ? mosaic::ecs::ColliderShape::Box : mosaic::ecs::ColliderShape::Sphere;
        col.half_extents = glm::vec3(0.45f);
        col.radius = 0.45f;
        auto &rb = world.Add<mosaic::ecs::RigidbodyComponent>(e);
        rb.motion_type = mosaic::ecs::MotionType::Dynamic;
        rb.mass = 1.0f + 0.25f * static_cast<f32>(i);
        bodies.push_back(e);
      }

      mosaic::world::UpdateTransforms(world, 1u);

      constexpr f32 kDt = 1.0f / 60.0f;
      for (int step = 0; step < 90; ++step) {
        scene.StepFixed(world, kDt, 1, true);
      }

      std::vector<BodyPose> poses;
      poses.reserve(bodies.size());
      for (const mosaic::ecs::Entity e : bodies) {
        const auto &tr = world.Get<mosaic::ecs::TransformComponent>(e);
        poses.push_back(BodyPose{tr.position, tr.rotation});
      }

      scene.Shutdown();
      return poses;
    };

    const auto poses_a = run_deterministic_world();
    const auto poses_b = run_deterministic_world();
    REQUIRE(poses_a.size() == poses_b.size());
    REQUIRE(poses_a.size() == 8u);

    /* Ensure the stack actually fell and collided. */
    CHECK(poses_a.back().pos.y < 8.5f);

    for (std::size_t i = 0u; i < poses_a.size(); ++i) {
      CHECK(std::memcmp(&poses_a[i].pos, &poses_b[i].pos, sizeof(glm::vec3)) == 0);
      CHECK(std::memcmp(&poses_a[i].rot, &poses_b[i].rot, sizeof(glm::quat)) == 0);
    }
  }

  TEST_CASE("ColliderShape::Mesh without MeshColliderComponent skips fallback box and retries") {
    mosaic::physics::Scene scene;
    REQUIRE(scene.Initialize(128u, 1));

    mosaic::ecs::World world;
    const mosaic::ecs::Entity mesh_ent = world.Create();
    {
      auto &tr = mosaic::ecs::AddTransform(world, mesh_ent);
      tr.position = glm::vec3(0.0f, 0.0f, 0.0f);
      auto &col = world.Add<mosaic::ecs::ColliderComponent>(mesh_ent);
      col.shape = mosaic::ecs::ColliderShape::Mesh;
      auto &rb = world.Add<mosaic::ecs::RigidbodyComponent>(mesh_ent);
      rb.motion_type = mosaic::ecs::MotionType::Static;
    }
    mosaic::world::UpdateTransforms(world, 1u);

    /* Without MeshColliderComponent, no bogus 0.5m box body is created. */
    scene.StepSimulation(world, 1.0f / 60.0f, 1);
    CHECK(world.Get<mosaic::ecs::RigidbodyComponent>(mesh_ent).body_id == ~0u);

    mosaic::physics::RayHit hit{};
    CHECK_FALSE(
        scene.RayCast(glm::vec3(0.0f, 5.0f, 0.0f), glm::vec3(0.0f, -1.0f, 0.0f), 10.0f, hit));

    /* Attaching a valid MeshColliderComponent allows the next step to cook
       and register the real triangle mesh collider cleanly. */
    auto &mc = world.Add<mosaic::ecs::MeshColliderComponent>(mesh_ent);
    mc.vertices = {
        glm::vec3(-5.0f, 0.0f, -5.0f),
        glm::vec3(5.0f, 0.0f, -5.0f),
        glm::vec3(5.0f, 0.0f, 5.0f),
        glm::vec3(-5.0f, 0.0f, 5.0f),
    };
    mc.indices = {0u, 2u, 1u, 0u, 3u, 2u};

    scene.StepSimulation(world, 1.0f / 60.0f, 1);
    CHECK(world.Get<mosaic::ecs::RigidbodyComponent>(mesh_ent).body_id != ~0u);

    /* Hit far outside any 0.5m box to verify the real 10m x 10m mesh was cooked. */
    REQUIRE(scene.RayCast(glm::vec3(3.0f, 5.0f, 0.0f), glm::vec3(0.0f, -1.0f, 0.0f), 10.0f, hit));
    CHECK(hit.entity == mesh_ent);
    CHECK(hit.point.y == doctest::Approx(0.0f).epsilon(0.05f));

    scene.Shutdown();
  }

  TEST_CASE("A triangle mesh collider works again after a round trip through JSON") {
    const auto type = mosaic::serialize::DescribeComponent<mosaic::ecs::MeshColliderComponent>(
        "mesh_collider", "Mesh Collider", "Physics", 0u);
    mosaic::ecs::World before;
    const mosaic::ecs::Entity authored = before.Create();
    before.Add<mosaic::ecs::MeshColliderComponent>(
        authored, mosaic::ecs::MeshColliderComponent{.vertices = {{-5.0f, 0.0f, -5.0f},
                                                                  {5.0f, 0.0f, -5.0f},
                                                                  {5.0f, 0.0f, 5.0f},
                                                                  {-5.0f, 0.0f, 5.0f}},
                                                     .indices = {0u, 2u, 1u, 0u, 3u, 2u}});
    const auto json = type.write_json(before, authored);
    REQUIRE(json.has_value());

    mosaic::ecs::World world;
    const mosaic::ecs::Entity ground = world.Create();
    mosaic::ecs::AddTransform(world, ground);
    world.Add<mosaic::ecs::ColliderComponent>(ground).shape = mosaic::ecs::ColliderShape::Mesh;
    world.Add<mosaic::ecs::RigidbodyComponent>(ground).motion_type =
        mosaic::ecs::MotionType::Static;
    REQUIRE(type.read_json(world, ground, json->View()).has_value());
    mosaic::world::UpdateTransforms(world, 1u);

    mosaic::physics::Scene scene;
    REQUIRE(scene.Initialize(16u, 1));
    scene.StepSimulation(world, 1.0f / 60.0f, 1);
    mosaic::physics::RayHit hit{};
    REQUIRE(scene.RayCast(glm::vec3(3.0f, 5.0f, 0.0f), glm::vec3(0.0f, -1.0f, 0.0f), 10.0f, hit));
    CHECK(hit.entity == ground);
    scene.Shutdown();

    /* Files from before the geometry was saved hold only this field. */
    const auto old = mosaic::JsonValue::Parse(R"({"convex": true})");
    REQUIRE(old.has_value());
    REQUIRE(type.read_json(world, ground, old->View()).has_value());
    CHECK(world.Get<mosaic::ecs::MeshColliderComponent>(ground).convex);
  }

  TEST_CASE("An in-memory collider without geometry is no obstacle until it gets some") {
    using mosaic::ecs::ColliderShape;
    mosaic::physics::Scene scene;
    REQUIRE(scene.Initialize(16u, 1));
    mosaic::ecs::World world;
    const mosaic::ecs::Entity chunk = world.Create();
    mosaic::ecs::AddTransform(world, chunk);
    world.Add<mosaic::ecs::ColliderComponent>(chunk).shape = ColliderShape::InMemory;
    world.Add<mosaic::ecs::MeshColliderComponent>(chunk);
    world.Add<mosaic::ecs::RigidbodyComponent>(chunk).motion_type = mosaic::ecs::MotionType::Static;
    mosaic::world::UpdateTransforms(world, 1u);

    const auto hits_chunk = [&] {
      mosaic::physics::RayHit hit{};
      return scene.RayCast(glm::vec3(0.2f, 5.0f, 0.2f), glm::vec3(0.0f, -1.0f, 0.0f), 10.0f, hit);
    };
    scene.StepSimulation(world, 1.0f / 60.0f, 1);
    CHECK_FALSE(hits_chunk());

    auto &geometry = world.Get<mosaic::ecs::MeshColliderComponent>(chunk);
    geometry.box_centers = {{0.0f, 0.0f, 0.0f}};
    geometry.box_half_extents = {{1.0f, 1.0f, 1.0f}};
    REQUIRE(scene.QueueColliderUpdate(world, chunk).has_value());
    for (int i = 0; i < 500 && !hits_chunk(); ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
      scene.StepSimulation(world, 1.0f / 60.0f, 1);
    }
    CHECK(hits_chunk());
    scene.Shutdown();
  }

  TEST_CASE("A body lands on a floor with a mirrored scale") {
    using mosaic::ecs::ColliderShape;
    const mosaic::ecs::MeshColliderComponent mesh{.vertices = {{-5.0f, 0.0f, -5.0f},
                                                               {5.0f, 0.0f, -5.0f},
                                                               {5.0f, 0.0f, 5.0f},
                                                               {-5.0f, 0.0f, 5.0f}},
                                                  .indices = {0u, 2u, 1u, 0u, 3u, 2u}};
    const mosaic::ecs::MeshColliderComponent boxes{.box_centers = {{0.0f, -0.5f, 0.0f}},
                                                   .box_half_extents = {{5.0f, 0.5f, 5.0f}}};
    struct Floor {
      std::string name;
      ColliderShape shape;
      const mosaic::ecs::MeshColliderComponent &geometry;
    };
    const Floor floors[] = {{"mesh", ColliderShape::Mesh, mesh},
                            {"in-memory mesh", ColliderShape::InMemory, mesh},
                            {"in-memory boxes", ColliderShape::InMemory, boxes}};
    const glm::vec3 scales[] = {
        {1.0f, 1.0f, 1.0f}, {-1.0f, 1.0f, 1.0f}, {1.0f, 1.0f, -1.0f}, {-1.0f, 1.0f, -1.0f}};

    for (const Floor &floor : floors) {
      for (const glm::vec3 &scale : scales) {
        CAPTURE(floor.name);
        CAPTURE(scale.x);
        CAPTURE(scale.z);
        mosaic::physics::Scene scene;
        REQUIRE(scene.Initialize(16u, 1));
        mosaic::ecs::World world;

        const mosaic::ecs::Entity ground = world.Create();
        mosaic::ecs::AddTransform(world, ground).scale = scale;
        world.Add<mosaic::ecs::ColliderComponent>(ground).shape = floor.shape;
        world.Add<mosaic::ecs::MeshColliderComponent>(ground) = floor.geometry;
        world.Add<mosaic::ecs::RigidbodyComponent>(ground).motion_type =
            mosaic::ecs::MotionType::Static;

        const mosaic::ecs::Entity ball = world.Create();
        mosaic::ecs::AddTransform(world, ball).position = {2.0f, 1.0f, 1.0f};
        auto &collider = world.Add<mosaic::ecs::ColliderComponent>(ball);
        collider.shape = ColliderShape::Sphere;
        collider.radius = 0.5f;
        world.Add<mosaic::ecs::RigidbodyComponent>(ball);
        mosaic::world::UpdateTransforms(world, 1u);

        for (int i = 0; i < 90; ++i)
          scene.StepSimulation(world, 1.0f / 60.0f, 1);
        CHECK(world.Get<mosaic::ecs::TransformComponent>(ball).position.y ==
              doctest::Approx(0.5f).epsilon(0.1f));
        scene.Shutdown();
      }
    }
  }

  TEST_CASE("Scene::OptimizeBroadPhase succeeds and two CharacterVirtual entities collide") {
    mosaic::physics::Scene scene;
    REQUIRE(scene.Initialize(128u, 1));

    mosaic::ecs::World world;

    /* Static ground plane so both characters stay supported on Y = 0. */
    const mosaic::ecs::Entity floor = world.Create();
    {
      auto &tr = mosaic::ecs::AddTransform(world, floor);
      tr.position = glm::vec3(0.0f, -0.5f, 0.0f);
      auto &col = world.Add<mosaic::ecs::ColliderComponent>(floor);
      col.shape = mosaic::ecs::ColliderShape::Box;
      col.half_extents = glm::vec3(20.0f, 0.5f, 20.0f);
      auto &rb = world.Add<mosaic::ecs::RigidbodyComponent>(floor);
      rb.motion_type = mosaic::ecs::MotionType::Static;
    }

    auto spawn_char = [&](f32 x) -> mosaic::ecs::Entity {
      const mosaic::ecs::Entity e = world.Create();
      auto &tr = mosaic::ecs::AddTransform(world, e);
      tr.position = glm::vec3(x, 1.0f, 0.0f);
      auto &cc = world.Add<mosaic::ecs::CharacterControllerComponent>(e);
      cc.radius = 0.4f;
      cc.half_height = 0.6f;
      cc.gravity_factor = 0.0f;
      return e;
    };

    const mosaic::ecs::Entity char_a = spawn_char(-1.0f);
    const mosaic::ecs::Entity char_b = spawn_char(1.0f);
    mosaic::world::UpdateTransforms(world, 1u);

    /* Create floor body + characters, then optimize broad phase. */
    scene.StepFixed(world, 1.0f / 60.0f, 1);
    scene.OptimizeBroadPhase();
    CHECK(scene.CharacterCount() == 2u);

    /* Drive both CharacterVirtual entities directly toward each other for 1.5s. */
    for (int step = 0; step < 90; ++step) {
      world.Get<mosaic::ecs::CharacterControllerComponent>(char_a).velocity =
          glm::vec3(3.0f, 0.0f, 0.0f);
      world.Get<mosaic::ecs::CharacterControllerComponent>(char_b).velocity =
          glm::vec3(-3.0f, 0.0f, 0.0f);
      scene.StepFixed(world, 1.0f / 60.0f, 1);
    }

    const f32 ax = world.Get<mosaic::ecs::TransformComponent>(char_a).position.x;
    const f32 bx = world.Get<mosaic::ecs::TransformComponent>(char_b).position.x;
    /* Characters must collide and stop before passing through each other
     * (combined radii = 0.8m). */
    CHECK(ax < bx);
    CHECK((bx - ax) >= 0.70f);

    scene.Shutdown();
  }

#endif

  TEST_CASE("Collider rotation_euler and character max_slope are radians") {
    CHECK(mosaic::ecs::CharacterControllerComponent{}.max_slope ==
          doctest::Approx(glm::radians(50.0f)));

    mosaic::physics::Scene scene;
    REQUIRE(scene.Initialize(64u, 1));
    mosaic::ecs::World world;
    const mosaic::ecs::Entity e = world.Create();
    mosaic::ecs::AddTransform(world, e);
    auto &col = world.Add<mosaic::ecs::ColliderComponent>(e);
    col.half_extents = {3.0f, 0.5f, 0.5f};
    col.rotation_euler = {0.0f, glm::radians(90.0f), 0.0f};
    world.Add<mosaic::ecs::RigidbodyComponent>(e).motion_type = mosaic::ecs::MotionType::Static;
    mosaic::world::UpdateTransforms(world, 1u);
    scene.StepSimulation(world, 1.0f / 60.0f, 1);

    std::array<mosaic::ecs::Entity, 2> found{};
    const glm::quat identity(1.0f, 0.0f, 0.0f, 0.0f);
    CHECK(scene.OverlapBox({0.0f, 0.0f, 2.5f}, glm::vec3(0.1f), identity, found) == 1u);
    CHECK(scene.OverlapBox({2.5f, 0.0f, 0.0f}, glm::vec3(0.1f), identity, found) == 0u);
    scene.Shutdown();
  }

  TEST_CASE("Tiny box/cylinder colliders clamp convex radius without crashing") {
    mosaic::physics::Scene scene;
    REQUIRE(scene.Initialize(64u, 1).has_value());
    mosaic::ecs::World world;

    const mosaic::ecs::Entity box = world.Create();
    mosaic::ecs::AddTransform(world, box);
    auto &bcol = world.Add<mosaic::ecs::ColliderComponent>(box);
    bcol.shape = mosaic::ecs::ColliderShape::Box;
    bcol.half_extents = {0.01f, 0.01f, 0.01f};
    world.Add<mosaic::ecs::RigidbodyComponent>(box).motion_type = mosaic::ecs::MotionType::Static;

    const mosaic::ecs::Entity cyl = world.Create();
    mosaic::ecs::AddTransform(world, cyl);
    auto &ccol = world.Add<mosaic::ecs::ColliderComponent>(cyl);
    ccol.shape = mosaic::ecs::ColliderShape::Cylinder;
    ccol.half_height = 0.01f;
    ccol.radius = 0.01f;
    world.Add<mosaic::ecs::RigidbodyComponent>(cyl).motion_type = mosaic::ecs::MotionType::Static;

    mosaic::world::UpdateTransforms(world, 1u);
    scene.StepSimulation(world, 1.0f / 60.0f, 1);
    CHECK(world.Get<mosaic::ecs::RigidbodyComponent>(box).body_id != ~0u);
    CHECK(world.Get<mosaic::ecs::RigidbodyComponent>(cyl).body_id != ~0u);
    scene.Shutdown();
  }

  TEST_CASE("A step that needs more temporary memory than configured still runs") {
    mosaic::physics::PhysicsConfig config;
    config.temp_allocator_bytes = 1u; /* raised to the smallest size, 1 MiB */
    mosaic::physics::Scene scene;
    REQUIRE(scene.Initialize(config));

    mosaic::ecs::World world;
    const auto add_box = [&](const glm::vec3 &position, mosaic::ecs::MotionType motion,
                             const glm::vec3 &half_extents) {
      const mosaic::ecs::Entity e = world.Create();
      mosaic::ecs::AddTransform(world, e).position = position;
      auto &col = world.Add<mosaic::ecs::ColliderComponent>(e);
      col.shape = mosaic::ecs::ColliderShape::Box;
      col.half_extents = half_extents;
      world.Add<mosaic::ecs::RigidbodyComponent>(e).motion_type = motion;
      return e;
    };
    add_box({0.0f, -0.5f, 0.0f}, mosaic::ecs::MotionType::Static, {50.0f, 0.5f, 50.0f});
    const mosaic::ecs::Entity box =
        add_box({0.0f, 0.5f, 0.0f}, mosaic::ecs::MotionType::Dynamic, glm::vec3(0.5f));
    mosaic::world::UpdateTransforms(world, 1u);

    for (int i = 0; i < 30; ++i)
      scene.StepFixed(world, 1.0f / 60.0f);
    CHECK(world.Get<mosaic::ecs::TransformComponent>(box).position.y ==
          doctest::Approx(0.5f).epsilon(0.05));
  }

  TEST_CASE("Scene::Initialize rejects an impossible body budget") {
    mosaic::physics::Scene scene;
    const mosaic::VoidResult result = scene.Initialize(0xFFFFFFFFu, 1);
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().category == mosaic::ErrorCategory::InvalidArgument);
    CHECK(result.error().message.find("max_bodies") != std::string::npos);
    CHECK_FALSE(scene.IsInitialized());
  }

  MOSAIC_ALLOW_DEPRECATED_BEGIN
  TEST_CASE("The deprecated is_sensor and layer mask queries still work") {
    mosaic::physics::Scene scene;
    REQUIRE(scene.Initialize(128u, 1));
    mosaic::ecs::World world;
    const auto spawn = [&world](f32 x, bool is_sensor, u8 layer) {
      const mosaic::ecs::Entity e = world.Create();
      mosaic::ecs::AddTransform(world, e).position = {x, 0.0f, 0.0f};
      world.Add<mosaic::ecs::ColliderComponent>(e).layer = layer;
      auto &rb = world.Add<mosaic::ecs::RigidbodyComponent>(e);
      rb.motion_type = mosaic::ecs::MotionType::Static;
      rb.is_sensor = is_sensor;
      return e;
    };
    (void)spawn(0.0f, true, 0u);
    const mosaic::ecs::Entity near_body = spawn(3.0f, false, 0u);
    const mosaic::ecs::Entity far_body = spawn(6.0f, false, 2u);
    mosaic::world::UpdateTransforms(world, 1u);
    scene.StepSimulation(world, 1.0f / 60.0f, 1);

    const glm::vec3 from{-3.0f, 0.0f, 0.0f};
    const glm::vec3 along{1.0f, 0.0f, 0.0f};
    mosaic::physics::RayHit hit{};
    REQUIRE(scene.RayCast(from, along, 20.0f, hit));
    CHECK(hit.entity == near_body);
    REQUIRE(scene.RayCast(from, along, 20.0f, hit, 1u << 2u));
    CHECK(hit.entity == far_body);
    std::array<mosaic::ecs::Entity, 4> found{};
    CHECK(scene.OverlapSphere({3.0f, 0.0f, 0.0f}, 5.0f, found) == 2u);
    CHECK(scene.OverlapSphere({3.0f, 0.0f, 0.0f}, 5.0f, found, 1u << 2u) == 1u);
    CHECK(found[0] == far_body);
    scene.Shutdown();
  }
  MOSAIC_ALLOW_DEPRECATED_END

} /* TEST_SUITE("PhysicsGameplay") */
