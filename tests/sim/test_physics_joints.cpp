#include <doctest.h>

#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/transforms.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/physics/components.hpp>
#include <mosaic/physics/scene.hpp>

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>

/* Joints with motors, limits and a break force, and the forces, damping, groups and contact speeds
   that realistic motion needs. Every value is compared with the one that mechanics predicts. */

using namespace mosaic;

namespace {

constexpr f32 kDt = 1.0f / 60.0f;
constexpr f32 kGravity = 9.81f;

struct Lab {
  physics::Scene scene;
  ecs::World world;

  Lab() { REQUIRE(scene.Initialize(256u, 1)); }

  ecs::Entity Box(const glm::vec3 &position, const glm::vec3 &half_extents,
                  const ecs::RigidbodyComponent &body = {}) {
    const ecs::Entity entity = world.Create();
    ecs::AddTransform(world, entity).position = position;
    world.Add<ecs::ColliderComponent>(entity).half_extents = half_extents;
    world.Add<ecs::RigidbodyComponent>(entity, body);
    return entity;
  }

  void Run(f32 seconds) {
    const int steps = static_cast<int>(std::lround(seconds / kDt));
    for (int i = 0; i < steps; ++i)
      scene.StepFixed(world, kDt);
  }

  glm::vec3 Position(ecs::Entity entity) {
    return world.Get<ecs::TransformComponent>(entity).position;
  }
  glm::quat Rotation(ecs::Entity entity) {
    return world.Get<ecs::TransformComponent>(entity).rotation;
  }
};

/* Angle between a body's local direction and a world direction. */
f32 AngleTo(const glm::quat &rotation, const glm::vec3 &local, const glm::vec3 &world_dir) {
  return std::acos(std::clamp(glm::dot(rotation * local, world_dir), -1.0f, 1.0f));
}

} /* namespace */

TEST_SUITE("PhysicsJoints") {
  TEST_CASE("A hinge motor turns a door at its speed and holds an angle") {
    Lab lab;
    const ecs::Entity door =
        lab.Box({0.5f, 1.0f, 0.0f}, {0.5f, 1.0f, 0.05f}, {.mass = 20.0f, .gravity_factor = 0.0f});
    auto &joint = lab.world.Add<ecs::JointComponent>(door);
    joint.type = ecs::JointType::Hinge;
    joint.anchor_a = {-0.5f, 0.0f, 0.0f};
    joint.anchor_b = {0.0f, 1.0f, 0.0f};
    joint.motor = ecs::JointMotor::Velocity;
    joint.motor_target = -1.5f; /* The world turns backwards as seen from the door. */
    lab.Run(1.0f);
    CHECK(lab.scene.AngularVelocity(lab.world, door).y == doctest::Approx(1.5f).epsilon(0.02));

    /* A new target does not make the joint again, so the angle still counts from the start. */
    auto &held = lab.world.Get<ecs::JointComponent>(door);
    held.motor = ecs::JointMotor::Position;
    held.motor_target = -0.5f;
    lab.Run(3.0f);
    CHECK(glm::angle(lab.Rotation(door)) == doctest::Approx(0.5f).epsilon(0.03));
    CHECK(glm::length(lab.scene.AngularVelocity(lab.world, door)) < 0.01f);
  }

  TEST_CASE("A slider lifts a platform along its axis, up to its limit") {
    Lab lab;
    const ecs::Entity lift = lab.Box({0.0f, 1.0f, 0.0f}, {1.0f, 0.1f, 1.0f}, {.mass = 50.0f});
    auto &joint = lab.world.Add<ecs::JointComponent>(lift);
    joint.type = ecs::JointType::Slider;
    joint.anchor_b = {0.0f, 1.0f, 0.0f};
    joint.enable_limits = true;
    joint.min_limit = -2.0f;
    joint.max_limit = 0.0f;
    joint.motor = ecs::JointMotor::Velocity;
    joint.motor_target = -1.0f;
    joint.motor_max_force = 5000.0f;
    lab.Run(1.0f);
    CHECK(lab.Position(lift).y == doctest::Approx(2.0f).epsilon(0.03));
    lab.scene.AddImpulse(lab.world, lift, {500.0f, 0.0f, 0.0f});
    lab.Run(3.0f);
    CHECK(lab.Position(lift).y == doctest::Approx(3.0f).epsilon(0.01));
    CHECK(std::abs(lab.Position(lift).x) < 0.01f);

    /* A motor weaker than the weight of 490 N lets it down again. */
    lab.world.Get<ecs::JointComponent>(lift).motor_max_force = 100.0f;
    lab.Run(3.0f);
    CHECK(lab.Position(lift).y == doctest::Approx(1.0f).epsilon(0.02));
  }

  TEST_CASE("A swing-twist joint stops at its cone, and its motor holds a rotation") {
    Lab lab;
    /* An arm that points along +X and hangs from its left end. */
    const ecs::Entity arm = lab.Box({0.5f, 2.0f, 0.0f}, {0.5f, 0.05f, 0.05f}, {.mass = 3.0f});
    auto &joint = lab.world.Add<ecs::JointComponent>(arm);
    joint.type = ecs::JointType::SwingTwist;
    joint.anchor_a = {-0.5f, 0.0f, 0.0f};
    joint.anchor_b = {0.0f, 2.0f, 0.0f};
    joint.hinge_axis = {1.0f, 0.0f, 0.0f};
    joint.enable_limits = true;
    joint.min_limit = -0.2f;
    joint.max_limit = 0.2f;
    joint.swing_limit = 0.6f;
    lab.Run(4.0f);
    const glm::vec3 x{1.0f, 0.0f, 0.0f};
    CHECK(AngleTo(lab.Rotation(arm), x, x) == doctest::Approx(0.6f).epsilon(0.05));

    /* Hold it 0.3 rad above the horizontal against its weight. */
    const glm::quat raised = glm::angleAxis(0.3f, glm::vec3(0.0f, 0.0f, 1.0f));
    auto &held = lab.world.Get<ecs::JointComponent>(arm);
    held.motor = ecs::JointMotor::Position;
    held.motor_rotation = glm::inverse(raised);
    held.motor_frequency = 8.0f;
    lab.Run(3.0f);
    CHECK(AngleTo(lab.Rotation(arm), x, raised * x) < 0.05f);
  }

  TEST_CASE("Limits count from the rest rotation, not from the pose in which the joint is made") {
    Lab lab;
    const glm::vec3 z{0.0f, 0.0f, 1.0f};
    const ecs::Entity arm = lab.Box({0.0f, 1.5f, 0.0f}, {0.5f, 0.05f, 0.05f}, {.mass = 3.0f});
    /* Made while it points straight up, although its rest is along +X. */
    lab.world.Get<ecs::TransformComponent>(arm).rotation = glm::angleAxis(1.5707963f, z);
    auto &joint = lab.world.Add<ecs::JointComponent>(arm);
    joint.type = ecs::JointType::Hinge;
    joint.anchor_a = {-0.5f, 0.0f, 0.0f};
    joint.anchor_b = {0.0f, 1.0f, 0.0f};
    joint.hinge_axis = z;
    joint.enable_limits = true;
    joint.min_limit = -2.0f; /* The arm may rise, and the world then turns by a negative angle. */
    joint.max_limit = 0.0f;
    joint.use_rest_rotation = true;
    lab.scene.StepFixed(lab.world, kDt);
    lab.scene.AddImpulse(lab.world, arm, {2.0f, 0.0f, 0.0f});
    lab.Run(4.0f);
    const glm::vec3 x{1.0f, 0.0f, 0.0f};
    CHECK(AngleTo(lab.Rotation(arm), x, x) < 0.05f);
  }

  TEST_CASE("A joint breaks under more than its break force") {
    Lab lab;
    const auto hang = [&](f32 x, f32 break_force) {
      const ecs::Entity weight =
          lab.Box({x, 5.0f, 0.0f}, glm::vec3(0.2f), {.mass = 10.0f, .angular_damping = 1.0f});
      auto &joint = lab.world.Add<ecs::JointComponent>(weight);
      joint.type = ecs::JointType::Point;
      joint.anchor_a = {0.0f, 0.2f, 0.0f};
      joint.anchor_b = {x, 5.2f, 0.0f};
      joint.break_force = break_force;
      return weight;
    };
    const f32 weight_force = 10.0f * kGravity;
    const ecs::Entity strong = hang(0.0f, weight_force * 1.2f);
    const ecs::Entity weak = hang(3.0f, weight_force * 0.8f);
    lab.Run(1.0f);
    CHECK(lab.world.Get<ecs::JointComponent>(strong).enabled);
    CHECK(lab.Position(strong).y == doctest::Approx(5.0f).epsilon(0.01));
    CHECK_FALSE(lab.world.Get<ecs::JointComponent>(weak).enabled);
    CHECK(lab.Position(weak).y < 1.0f);
  }

  TEST_CASE("Bodies of one collision group pass through each other") {
    Lab lab;
    const auto pair = [&](f32 x, u32 group_a, u32 group_b) {
      const ecs::RigidbodyComponent floating{.gravity_factor = 0.0f};
      const ecs::Entity a = lab.Box({x, 0.0f, 0.0f}, glm::vec3(0.5f), floating);
      const ecs::Entity b = lab.Box({x, 0.0f, 0.5f}, glm::vec3(0.5f), floating);
      lab.world.Get<ecs::ColliderComponent>(a).collision_group = group_a;
      lab.world.Get<ecs::ColliderComponent>(b).collision_group = group_b;
      return std::pair{a, b};
    };
    const auto same = pair(0.0f, 7u, 7u);
    const auto different = pair(5.0f, 7u, 8u);
    const auto none = pair(10.0f, 0u, 0u);
    lab.Run(0.5f);
    const auto gap = [&](const auto &bodies) {
      return lab.Position(bodies.second).z - lab.Position(bodies.first).z;
    };
    CHECK(gap(same) == doctest::Approx(0.5f));
    CHECK(gap(different) > 0.9f);
    CHECK(gap(none) > 0.9f);
  }

  TEST_CASE("Impact speed, damping, gravity and off-center impulses match mechanics") {
    Lab lab;
    const ecs::Entity floor = lab.Box({0.0f, -0.5f, 0.0f}, {20.0f, 0.5f, 20.0f},
                                      {.motion_type = ecs::MotionType::Static});
    const ecs::Entity ball =
        lab.Box({0.0f, 2.25f, 0.0f}, glm::vec3(0.25f), {.linear_damping = 0.0f});
    f32 impact = 0.0f;
    for (int i = 0; i < 60; ++i) {
      lab.scene.StepFixed(lab.world, kDt);
      for (const physics::ContactEvent &event : lab.scene.ContactEvents()) {
        if (event.type == physics::ContactType::Begin && impact == 0.0f &&
            (event.a == ball || event.b == ball) && (event.a == floor || event.b == floor))
          impact = event.speed;
      }
    }
    CHECK(impact == doctest::Approx(std::sqrt(2.0f * kGravity * 2.0f)).epsilon(0.05));

    const ecs::Entity slowed = lab.Box({5.0f, 5.0f, 0.0f}, glm::vec3(0.25f),
                                       {.gravity_factor = 0.0f, .linear_damping = 1.0f});
    lab.scene.StepFixed(lab.world, kDt);
    lab.scene.SetLinearVelocity(lab.world, slowed, {0.0f, 0.0f, 4.0f});
    lab.Run(1.0f);
    CHECK(lab.scene.LinearVelocity(lab.world, slowed).z ==
          doctest::Approx(4.0f * std::exp(-1.0f)).epsilon(0.03));

    /* Impulse J at distance r from the center of a 1 kg cube with side 0.5: w = J r / I. */
    const ecs::Entity spun = lab.Box({-5.0f, 5.0f, 0.0f}, glm::vec3(0.25f),
                                     {.gravity_factor = 0.0f, .angular_damping = 0.0f});
    lab.scene.StepFixed(lab.world, kDt);
    lab.scene.AddImpulseAt(lab.world, spun, {0.0f, 0.0f, 0.1f}, {-4.75f, 5.0f, 0.0f});
    lab.scene.StepFixed(lab.world, kDt);
    const f32 inertia = 0.5f * 0.5f / 6.0f;
    CHECK(lab.scene.LinearVelocity(lab.world, spun).z == doctest::Approx(0.1f).epsilon(0.02));
    CHECK(lab.scene.AngularVelocity(lab.world, spun).y ==
          doctest::Approx(-0.1f * 0.25f / inertia).epsilon(0.02));

    lab.scene.SetGravity({0.0f, 3.0f, 0.0f});
    CHECK(lab.scene.Gravity().y == doctest::Approx(3.0f));
    const ecs::Entity floats = lab.Box({0.0f, 5.0f, 5.0f}, glm::vec3(0.25f));
    lab.Run(0.5f);
    CHECK(lab.scene.LinearVelocity(lab.world, floats).y == doctest::Approx(1.5f).epsilon(0.05));
  }

  TEST_CASE("A character controller that is turned off leaves the simulation and comes back") {
    Lab lab;
    lab.Box({0.0f, -0.5f, 0.0f}, {10.0f, 0.5f, 10.0f}, {.motion_type = ecs::MotionType::Static});
    const ecs::Entity character = lab.world.Create();
    ecs::AddTransform(lab.world, character).position = {0.0f, 3.0f, 0.0f};
    lab.world.Add<ecs::CharacterControllerComponent>(character).enabled = false;
    lab.Run(0.5f);
    CHECK(lab.scene.CharacterCount() == 0u);
    CHECK(lab.Position(character).y == doctest::Approx(3.0f));

    lab.world.Get<ecs::CharacterControllerComponent>(character).enabled = true;
    lab.Run(2.0f);
    CHECK(lab.scene.CharacterCount() == 1u);
    CHECK(lab.world.Get<ecs::CharacterControllerComponent>(character).grounded);
    CHECK(lab.Position(character).y == doctest::Approx(0.9f).epsilon(0.05));

    lab.world.Get<ecs::CharacterControllerComponent>(character).enabled = false;
    lab.Run(0.1f);
    CHECK(lab.scene.CharacterCount() == 0u);
    physics::RayHit hit;
    REQUIRE(lab.scene.RayCast({0.0f, 5.0f, 0.0f}, {0.0f, -1.0f, 0.0f}, 10.0f, hit));
    CHECK(hit.point.y == doctest::Approx(0.0f));
  }
}
