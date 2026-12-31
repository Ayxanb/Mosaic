#include <doctest.h>

#include <mosaic/anim_physics/ragdoll.hpp>
#include <mosaic/animation/animation_system.hpp>
#include <mosaic/animation/components.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/transforms.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/math/math.hpp>
#include <mosaic/physics/components.hpp>
#include <mosaic/physics/scene.hpp>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <numeric>
#include <vector>

/* Ragdolls of a humanoid on a floor: how they start, fall, hold a pose and end. */

using namespace mosaic;
namespace anim = mosaic::animation;
namespace ragdolls = mosaic::anim_physics;

namespace {

constexpr f32 kDt = 1.0f / 60.0f;

enum Joint : u32 {
  kPelvis,
  kSpine,
  kChest,
  kNeck,
  kHead,
  kArmL,
  kElbowL,
  kHandL,
  kFingerL,
  kArmR,
  kElbowR,
  kHandR,
  kHipL,
  kKneeL,
  kFootL,
  kToeL,
  kHipR,
  kKneeR,
  kFootR,
  kToeR,
  kJoints
};

/* A person of 1.8 m in T-pose that faces +Z. The `awkward` one is in centimetres, with joint frames
   that point anywhere and a root transform to undo. */
assets::SkeletonAsset Person(bool awkward = false) {
  const f32 k = awkward ? 100.0f : 1.0f;
  assets::SkeletonAsset s;
  s.joint_names = {"Hips",         "Spine",       "Spine1",    "Neck",           "Head",
                   "LeftArm",      "LeftForeArm", "LeftHand",  "LeftHandIndex1", "RightArm",
                   "RightForeArm", "RightHand",   "LeftUpLeg", "LeftLeg",        "LeftFoot",
                   "LeftToeBase",  "RightUpLeg",  "RightLeg",  "RightFoot",      "RightToeBase"};
  s.parent_indices = {-1, 0, 1, 2, 3, 2, 5, 6, 7, 2, 9, 10, 0, 12, 13, 14, 0, 16, 17, 18};
  const glm::vec3 positions[kJoints] = {
      {0, 1.0f, 0},      {0, 1.1f, 0},      {0, 1.25f, 0},      {0, 1.5f, 0},
      {0, 1.6f, 0},      {0.2f, 1.45f, 0},  {0.48f, 1.45f, 0},  {0.74f, 1.45f, 0},
      {0.83f, 1.45f, 0}, {-0.2f, 1.45f, 0}, {-0.48f, 1.45f, 0}, {-0.74f, 1.45f, 0},
      {0.1f, 0.95f, 0},  {0.1f, 0.52f, 0},  {0.1f, 0.1f, 0},    {0.1f, 0.02f, 0.14f},
      {-0.1f, 0.95f, 0}, {-0.1f, 0.52f, 0}, {-0.1f, 0.1f, 0},   {-0.1f, 0.02f, 0.14f}};
  if (awkward)
    s.global_inverse = glm::rotate(glm::translate(glm::mat4(1.0f), {0, 0, 3}), 0.4f, {0, 1, 0});
  glm::mat4 mesh[kJoints];
  for (u32 j = 0u; j < kJoints; ++j) {
    const glm::quat frame = awkward ? glm::angleAxis(0.7f * static_cast<f32>(j + 1u),
                                                     glm::normalize(glm::vec3(1, j, 2)))
                                    : glm::quat(1, 0, 0, 0);
    mesh[j] = glm::translate(glm::mat4(1.0f), positions[j] * k) * glm::mat4_cast(frame);
    const i32 parent = s.parent_indices[j];
    s.local_bind_poses.push_back(
        glm::inverse(parent < 0 ? s.global_inverse : mesh[static_cast<u32>(parent)]) * mesh[j]);
    s.inverse_bind_matrices.push_back(glm::inverse(mesh[j]));
  }
  return s;
}

/* A person with a character controller on a floor, stepped in the order of the engine's phases. */
struct Stage {
  ecs::World world;
  physics::Scene scene;
  ecs::Entity person;
  u64 frame = 0u;

  /* The entity of the awkward person is in the middle of its capsule, that of the other at its
     feet, and its mesh is drawn turned and at another scale. */
  explicit Stage(bool awkward = false, glm::vec3 at = {3.0f, 0.0f, -2.0f}) {
    const glm::vec3 middle(0.0f, 0.9f, 0.0f);
    if (awkward)
      at += middle;
    REQUIRE(scene.Initialize(256u, 1).has_value());
    const ecs::Entity floor = world.Create();
    ecs::AddTransform(world, floor, ecs::TransformComponent{.position = {0.0f, -0.5f, 0.0f}});
    world.Add<ecs::ColliderComponent>(floor).half_extents = {50.0f, 0.5f, 50.0f};
    world.Add<ecs::RigidbodyComponent>(floor).motion_type = ecs::MotionType::Static;

    person = world.Create();
    ecs::AddTransform(world, person,
                      ecs::TransformComponent{.rotation = glm::angleAxis(0.6f, glm::vec3(0, 1, 0)),
                                              .position = at});
    world.Add<ecs::AnimatorComponent>(person);
    auto &skeleton = world.Add<ecs::SkeletonComponent>(person);
    skeleton.skeleton = Person(awkward);
    if (awkward)
      skeleton.mesh_to_entity =
          glm::scale(glm::rotate(glm::translate(glm::mat4(1.0f), -middle), 3.14159265f, {0, 1, 0}),
                     glm::vec3(0.01f));
    auto &controller = world.Add<ecs::CharacterControllerComponent>(person);
    controller.radius = 0.3f;
    controller.half_height = 0.6f;
    if (!awkward)
      controller.offset = middle;
    world.Add<ecs::RagdollComponent>(person);
  }

  void Run(int steps = 1) {
    for (int i = 0; i < steps; ++i) {
      scene.StepFixed(world, kDt);
      world::UpdateTransforms(world, ++frame);
      anim::UpdateAnimation(world, kDt);
      ragdolls::UpdateRagdolls(world, scene, kDt);
    }
  }

  ecs::RagdollComponent &Ragdoll() { return world.Get<ecs::RagdollComponent>(person); }
  ecs::CharacterControllerComponent &Controller() {
    return world.Get<ecs::CharacterControllerComponent>(person);
  }

  /* World transform of a joint of the drawn mesh, with the entity where it is now. */
  [[nodiscard]] glm::mat4 JointToWorld(u32 joint) {
    const auto &skeleton = world.Get<ecs::SkeletonComponent>(person);
    glm::vec3 position;
    glm::quat rotation;
    REQUIRE(world::GetWorldPose(world, person, position, rotation));
    return glm::translate(glm::mat4(1.0f), position) * glm::mat4_cast(rotation) *
           skeleton.mesh_to_entity * skeleton.current_palette[joint] *
           glm::inverse(skeleton.skeleton.inverse_bind_matrices[joint]);
  }
  [[nodiscard]] glm::vec3 At(u32 joint) { return JointToWorld(joint)[3]; }
  [[nodiscard]] std::vector<glm::vec3> Joints() {
    std::vector<glm::vec3> all;
    for (u32 j = 0u; j < kJoints; ++j)
      all.push_back(At(j));
    return all;
  }

  [[nodiscard]] u32 PartCount() {
    u32 count = 0u;
    for ([[maybe_unused]] auto [e, part] : world.View<ecs::RagdollPartComponent>())
      ++count;
    return count;
  }
};

f32 Largest(const std::vector<glm::vec3> &a, const std::vector<glm::vec3> &b) {
  f32 largest = 0.0f;
  for (size_t i = 0u; i < a.size(); ++i)
    largest = std::max(largest, glm::distance(a[i], b[i]));
  return largest;
}

/* Turns a joint in the pose that the animator shows without a clip. */
void Pose(Stage &stage, u32 joint, const glm::quat &turn) {
  auto &skeleton = stage.world.Get<ecs::SkeletonComponent>(stage.person).skeleton;
  skeleton.local_bind_poses[joint] = skeleton.local_bind_poses[joint] * glm::mat4_cast(turn);
  skeleton.InvalidateBindTrsCache();
}

} /* namespace */

TEST_SUITE("Ragdoll") {
  TEST_CASE("A humanoid gets a body for every large part") {
    for (const bool awkward : {false, true}) {
      CAPTURE(awkward);
      const assets::SkeletonAsset person = Person(awkward);
      const auto bones = ragdolls::MakeHumanoidRagdoll(person, 80.0f);
      REQUIRE(bones.has_value());
      CHECK(bones->size() == 15u);
      f32 mass = 0.0f;
      for (size_t i = 0u; i < bones->size(); ++i) {
        const ragdolls::RagdollBone &bone = (*bones)[i];
        CAPTURE(person.joint_names[bone.joint]);
        CHECK(bone.parent < static_cast<i32>(i));
        CHECK((bone.parent < 0) == (i == 0u));
        CHECK(bone.radius > 0.0f);
        CHECK(glm::distance(bone.start, bone.end) > 0.0f);
        mass += bone.mass;
        if (bone.joint == kKneeL || bone.joint == kElbowL || bone.joint == kElbowR) {
          CHECK(bone.type == ecs::JointType::Hinge);
          /* Bent by a right angle, a shin points back and a forearm to the front. */
          const glm::vec3 along = glm::normalize(bone.end - bone.start);
          const glm::vec3 bent = glm::angleAxis(1.5707963f, bone.axis) * along;
          CHECK(bent.z == doctest::Approx(bone.joint == kKneeL ? -1.0f : 1.0f).epsilon(0.01));
        }
      }
      CHECK(mass == doctest::Approx(80.0f));
    }
    assets::SkeletonAsset renamed = Person();
    renamed.joint_names[kPelvis] = "body_root";
    const auto bones = ragdolls::MakeHumanoidRagdoll(renamed, 80.0f);
    REQUIRE(bones.has_value());
    CHECK(bones->size() == 15u);
    CHECK(bones->front().joint == kPelvis);

    assets::SkeletonAsset snake = Person();
    for (std::string &name : snake.joint_names)
      name = "tail";
    CHECK_FALSE(ragdolls::MakeHumanoidRagdoll(snake, 80.0f).has_value());
  }

  TEST_CASE("A limp body falls down, holds together and comes to rest on the floor") {
    for (const bool awkward : {false, true}) {
      CAPTURE(awkward);
      Stage stage(awkward);
      stage.Run(30);
      const std::vector<glm::vec3> standing = stage.Joints();
      stage.Ragdoll().mode = ecs::RagdollMode::Limp;
      stage.Run(1);
      CHECK(stage.PartCount() == 15u);
      CHECK_FALSE(stage.Controller().enabled);
      CHECK(Largest(stage.Joints(), standing) < 1e-3f);
      stage.Run(1);
      CHECK(Largest(stage.Joints(), standing) < 0.02f); /* no jump at the start */

      std::vector<glm::vec3> last = stage.Joints();
      for (int i = 0; i < 300; ++i) {
        stage.Run(1);
        const std::vector<glm::vec3> now = stage.Joints();
        REQUIRE(std::ranges::all_of(now, [](const glm::vec3 &p) { return std::isfinite(p.y); }));
        REQUIRE(Largest(now, last) < 0.25f); /* 15 m/s: nothing explodes */
        last = now;
      }
      for (u32 j = 0u; j < kJoints; ++j) {
        CAPTURE(j);
        CHECK(last[j].y > -0.05f);
        CHECK(last[j].y < 0.6f);
      }
      CHECK(last[kPelvis].y < 0.35f);
      const std::pair<u32, u32> limbs[] = {{kHipL, kKneeL},   {kKneeL, kFootL},  {kArmL, kElbowL},
                                           {kElbowR, kHandR}, {kPelvis, kSpine}, {kNeck, kHead}};
      for (const auto &[a, b] : limbs)
        CHECK(glm::distance(last[a], last[b]) ==
              doctest::Approx(glm::distance(standing[a], standing[b])).epsilon(0.1));

      /* The origin of the mesh is below the pelvis, on the floor. */
      glm::vec3 position;
      glm::quat rotation;
      REQUIRE(world::GetWorldPose(stage.world, stage.person, position, rotation));
      CHECK(position.y == doctest::Approx(awkward ? 0.9f : 0.0f).epsilon(0.02));
      CHECK(glm::distance(glm::vec2(position.x, position.z),
                          glm::vec2(last[kPelvis].x, last[kPelvis].z)) < 0.15f);
    }
  }

  TEST_CASE("Knees and elbows bend one way only") {
    Stage stage;
    stage.Run(10);
    stage.Ragdoll().mode = ecs::RagdollMode::Limp;
    stage.Ragdoll().launch_velocity = {0.0f, 2.0f, -4.0f};
    stage.Run(1);
    const auto bend = [&](u32 upper, u32 middle, u32 lower, const glm::vec3 &toward) {
      const glm::vec3 a = glm::normalize(stage.At(middle) - stage.At(upper));
      const glm::vec3 b = glm::normalize(stage.At(lower) - stage.At(middle));
      const glm::mat3 now = glm::mat3(stage.JointToWorld(upper));
      return glm::dot(glm::cross(a, b), glm::normalize(now * toward));
    };
    for (int i = 0; i < 240; ++i) {
      stage.Run(1);
      /* The joint frames of this person are those of the mesh: x left, y up, z front. */
      REQUIRE(bend(kHipL, kKneeL, kFootL, {1, 0, 0}) > -0.2f);
      REQUIRE(bend(kHipR, kKneeR, kFootR, {1, 0, 0}) > -0.2f);
      REQUIRE(bend(kArmL, kElbowL, kHandL, {0, -1, 0}) > -0.2f);
      REQUIRE(bend(kArmR, kElbowR, kHandR, {0, 1, 0}) > -0.2f);
    }
  }

  TEST_CASE("The body keeps the speed of the character and takes a push") {
    Stage stage;
    stage.Run(10);
    for (int i = 0; i < 30; ++i) {
      stage.Controller().velocity.x = 3.0f;
      stage.Run(1);
    }
    stage.Ragdoll().mode = ecs::RagdollMode::Limp;
    stage.Ragdoll().launch_velocity = {0.0f, 0.0f, 2.0f};
    stage.Controller().velocity.x = 3.0f;
    stage.Run(2);
    const ecs::Entity pelvis = stage.Ragdoll().parts.front();
    const glm::vec3 velocity = stage.scene.LinearVelocity(stage.world, pelvis);
    CHECK(velocity.x == doctest::Approx(3.0f).epsilon(0.05));
    CHECK(velocity.z == doctest::Approx(2.0f).epsilon(0.05));
    CHECK(stage.Ragdoll().launch_velocity == glm::vec3(0.0f));
  }

  TEST_CASE("A powered body follows the animated pose, a limp one does not") {
    const auto lift = [](ecs::RagdollMode mode) {
      Stage stage(false, {0.0f, 5.0f, 0.0f});
      stage.scene.SetGravity(glm::vec3(0.0f));
      stage.Run(5);
      stage.Ragdoll().mode = mode;
      stage.Run(5);
      Pose(stage, kArmL, glm::angleAxis(0.9f, glm::vec3(0, 0, 1)));  /* the arm up */
      Pose(stage, kKneeR, glm::angleAxis(1.2f, glm::vec3(1, 0, 0))); /* the shin back */
      stage.Run(90);
      const glm::vec3 arm = glm::normalize(stage.At(kElbowL) - stage.At(kArmL));
      const glm::vec3 torso = glm::normalize(stage.At(kNeck) - stage.At(kChest));
      const glm::vec3 thigh = glm::normalize(stage.At(kKneeR) - stage.At(kHipR));
      const glm::vec3 shin = glm::normalize(stage.At(kFootR) - stage.At(kKneeR));
      return glm::vec2(std::acos(glm::dot(arm, torso)), std::acos(glm::dot(thigh, shin)));
    };
    const glm::vec2 powered = lift(ecs::RagdollMode::Powered);
    CHECK(powered.x == doctest::Approx(1.5707963f - 0.9f).epsilon(0.1));
    CHECK(powered.y == doctest::Approx(1.2f).epsilon(0.1));
    const glm::vec2 limp = lift(ecs::RagdollMode::Limp);
    CHECK(limp.x > 1.4f);
    CHECK(limp.y < 0.2f);
  }

  TEST_CASE("Switched off, it blends back and gives the character back its capsule") {
    Stage stage;
    stage.Run(10);
    stage.Ragdoll().mode = ecs::RagdollMode::Limp;
    stage.Run(180);
    stage.Ragdoll().mode = ecs::RagdollMode::Off;
    std::vector<glm::vec3> last = stage.Joints();
    stage.Run(1);
    CHECK(stage.PartCount() == 0u);
    CHECK(stage.Controller().enabled);
    for (int i = 0; i < 40; ++i) {
      const std::vector<glm::vec3> now = stage.Joints();
      CHECK(Largest(now, last) < 0.35f); /* a hand rises by 1.4 m in 0.3 s */
      last = now;
      stage.Run(1);
    }
    CHECK(stage.At(kPelvis).y == doctest::Approx(1.0f).epsilon(0.05));
    CHECK(stage.At(kFootL).y == doctest::Approx(0.1f).epsilon(0.05));
    CHECK(stage.Controller().grounded);
    CHECK(stage.Ragdoll().blend_time == 0.0f);
  }

  TEST_CASE("Limp again while it stands up, it falls from the pose that it has then") {
    Stage stage;
    stage.Run(10);
    stage.Ragdoll().mode = ecs::RagdollMode::Limp;
    stage.Run(180);
    stage.Ragdoll().mode = ecs::RagdollMode::Off;
    stage.Run(6);
    stage.Ragdoll().mode = ecs::RagdollMode::Limp;
    std::vector<glm::vec3> last = stage.Joints();
    for (int i = 0; i < 60; ++i) {
      stage.Run(1);
      const std::vector<glm::vec3> now = stage.Joints();
      CHECK(Largest(now, last) < 0.26f);
      last = now;
    }
    CHECK(stage.PartCount() == 15u);
    CHECK(last[kPelvis].y < 0.5f);
  }

  TEST_CASE("Another skeleton gets other bodies, and the character comes back in any case") {
    Stage stage;
    stage.Run(5);
    stage.Ragdoll().mode = ecs::RagdollMode::Limp;
    stage.Run(5);
    stage.world.Get<ecs::SkeletonComponent>(stage.person).skeleton = Person(true);
    stage.Run(2);
    CHECK(stage.PartCount() == 15u);

    auto &skeleton = stage.world.Get<ecs::SkeletonComponent>(stage.person);
    skeleton.skeleton = {};
    skeleton.current_palette.clear();
    stage.Run(2);
    CHECK(stage.PartCount() == 0u);
    CHECK_FALSE(stage.Controller().enabled);
    stage.Ragdoll().mode = ecs::RagdollMode::Off;
    stage.Run(1);
    CHECK(stage.Controller().enabled);
  }

  TEST_CASE("Parts go with their owner, and a copy of an entity gets its own") {
    Stage stage;
    stage.Run(5);
    stage.Ragdoll().mode = ecs::RagdollMode::Limp;
    stage.Run(5);

    const ecs::Entity copy = stage.world.Create();
    ecs::AddTransform(stage.world, copy, ecs::TransformComponent{.position = {-4.0f, 0.0f, 0.0f}});
    stage.world.Add<ecs::AnimatorComponent>(copy);
    stage.world.Add<ecs::SkeletonComponent>(copy).skeleton = Person();
    stage.world.Add<ecs::RagdollComponent>(copy, ecs::RagdollComponent(stage.Ragdoll()));
    stage.Run(5);
    CHECK(stage.PartCount() == 30u);
    CHECK(stage.world.Get<ecs::RagdollComponent>(copy).parts != stage.Ragdoll().parts);

    stage.world.Remove<ecs::RagdollComponent>(copy);
    stage.Run(1);
    CHECK(stage.PartCount() == 15u);
    stage.world.Destroy(stage.person);
    stage.Run(1);
    CHECK(stage.PartCount() == 0u);
  }

  TEST_CASE("Bones that do not fit leave the animation alone") {
    Stage stage;
    stage.Ragdoll().bones = {{.joint = 200u}};
    stage.Ragdoll().mode = ecs::RagdollMode::Limp;
    stage.Run(5);
    CHECK(stage.Ragdoll().failed);
    CHECK(stage.PartCount() == 0u);
    CHECK(stage.Controller().enabled);
    CHECK(stage.At(kPelvis).y == doctest::Approx(1.0f).epsilon(0.05));

    /* One bone is enough: the whole mesh moves with it. */
    stage.Ragdoll().bones = {{.joint = kSpine,
                              .start = {0, 0.9f, 0},
                              .end = {0, 1.3f, 0},
                              .radius = 0.2f,
                              .mass = 70.0f}};
    stage.Ragdoll().failed = false;
    stage.Run(120);
    CHECK(stage.PartCount() == 1u);
    CHECK(glm::distance(stage.At(kHipL), stage.At(kKneeL)) == doctest::Approx(0.43f).epsilon(0.01));
    CHECK(stage.At(kSpine).y < 0.5f);
  }
}
