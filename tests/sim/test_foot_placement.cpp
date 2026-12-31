#include <doctest.h>

#include <mosaic/animation/animation_system.hpp>
#include <mosaic/animation/components.hpp>
#include <mosaic/animation/foot_placement.hpp>
#include <mosaic/animation/humanoid.hpp>
#include <mosaic/animation/skinning.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/transforms.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/math/math.hpp>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

/* Foot placement on steps, slopes and gaps: where the ankles, the knees and the soles end up. */

using namespace mosaic;
namespace anim = mosaic::animation;

namespace {

constexpr f32 kDt = 1.0f / 60.0f;
constexpr f32 kAnkle = 0.1f; /* height of the ankle over the sole */

enum Joint : u32 { kPelvis, kHipL, kKneeL, kFootL, kToeL, kHipR, kKneeR, kFootR, kToeR, kJoints };

/* A biped that faces +Z with straight legs. The `awkward` one is stored as exporters do it: in
   centimetres, with joint frames that point anywhere, below an armature node that is turned, and
   with a root transform to undo. */
assets::SkeletonAsset Biped(bool awkward = false) {
  const f32 k = awkward ? 100.0f : 1.0f;
  assets::SkeletonAsset s;
  s.joint_names = {"mixamorig:Hips",     "mixamorig:LeftUpLeg",   "mixamorig:LeftLeg",
                   "mixamorig:LeftFoot", "mixamorig:LeftToeBase", "mixamorig:RightUpLeg",
                   "mixamorig:RightLeg", "mixamorig:RightFoot",   "mixamorig:RightToeBase"};
  s.parent_indices = {-1, 0, 1, 2, 3, 0, 5, 6, 7};
  const glm::vec3 positions[kJoints] = {{0, 1, 0},         {0.1f, 1, 0},       {0.1f, 0.55f, 0},
                                        {0.1f, kAnkle, 0}, {0.1f, 0, 0.15f},   {-0.1f, 1, 0},
                                        {-0.1f, 0.55f, 0}, {-0.1f, kAnkle, 0}, {-0.1f, 0, 0.15f}};
  const glm::mat4 armature =
      awkward ? glm::rotate(glm::mat4(1.0f), 1.5707963f, glm::vec3(1, 0, 0)) : glm::mat4(1.0f);
  if (awkward) {
    s.global_inverse = glm::rotate(glm::translate(glm::mat4(1.0f), {0, 0, 3}), 0.4f, {0, 1, 0});
    s.node_prefix.assign(kJoints, glm::mat4(1.0f));
    s.node_prefix[0] = armature;
  }
  glm::mat4 mesh[kJoints];
  for (u32 j = 0u; j < kJoints; ++j) {
    const glm::quat frame = awkward ? glm::angleAxis(0.7f * static_cast<f32>(j + 1u),
                                                     glm::normalize(glm::vec3(1, j, 2)))
                                    : glm::quat(1, 0, 0, 0);
    mesh[j] = glm::translate(glm::mat4(1.0f), positions[j] * k) * glm::mat4_cast(frame);
    const glm::mat4 parent = s.parent_indices[j] < 0 ? s.global_inverse * armature
                                                     : mesh[static_cast<u32>(s.parent_indices[j])];
    s.local_bind_poses.push_back(glm::inverse(parent) * mesh[j]);
    s.inverse_bind_matrices.push_back(glm::inverse(mesh[j]));
  }
  return s;
}

anim::Pose BindPose(const assets::SkeletonAsset &skeleton) {
  anim::Pose pose;
  for (const assets::BindTrs &bind : skeleton.EnsureBindTrsCache())
    pose.joints.push_back({bind.t, bind.r, bind.s});
  return pose;
}

/* Ground with one height for x > 0 and another for x < 0, tilted about the X axis. */
struct Ground {
  f32 left = 0.0f;
  f32 right = 0.0f;
  f32 slope = 0.0f; /* radians; rises towards -Z */
  bool present = true;
  glm::vec3 velocity{0.0f};

  [[nodiscard]] f32 Height(const glm::vec3 &at) const {
    return (at.x > 0.0f ? left : right) - std::tan(slope) * at.z;
  }
  [[nodiscard]] glm::vec3 Normal() const { return {0.0f, std::cos(slope), std::sin(slope)}; }

  static bool Cast(const void *context, const ecs::World &, ecs::Entity, const glm::vec3 &origin,
                   f32 distance, anim::GroundHit &hit) {
    const auto &ground = *static_cast<const Ground *>(context);
    const f32 height = ground.Height(origin);
    if (!ground.present || height > origin.y || height < origin.y - distance)
      return false;
    hit = {.point = {origin.x, height, origin.z},
           .normal = ground.Normal(),
           .velocity = ground.velocity};
    return true;
  }
};

/* A character that stands in its bind pose, evaluated again for every update as an animation is. */
struct Walker {
  assets::SkeletonAsset skeleton;
  Ground ground;
  glm::mat4 mesh_to_world{1.0f};
  ecs::FootPlacementComponent placement;
  anim::Pose animated;
  anim::Pose pose;
  ecs::World world;

  explicit Walker(bool awkward = false)
      : skeleton(Biped(awkward)), animated(BindPose(skeleton)), pose(animated) {
    if (awkward)
      mesh_to_world = glm::scale(glm::mat4(1.0f), glm::vec3(0.01f));
  }

  void Run(int updates = 60) {
    const anim::GroundQuery query{.cast = &Ground::Cast, .context = &ground};
    for (int i = 0; i < updates; ++i) {
      pose = animated;
      anim::SolveFootPlacement(skeleton, pose, mesh_to_world, query, world, ecs::InvalidEntity,
                               placement, kDt);
    }
  }

  [[nodiscard]] glm::mat4 World(const anim::Pose &of, u32 joint) const {
    const auto socket = anim::EvaluateBoneSocket(skeleton, of, skeleton.joint_names[joint]);
    REQUIRE(socket.has_value());
    return mesh_to_world * *socket;
  }
  [[nodiscard]] glm::vec3 At(u32 joint) const { return World(pose, joint)[3]; }

  /* How far the joint turned from its animated rotation, applied to the vertical. */
  [[nodiscard]] glm::vec3 SoleNormal(u32 joint) const {
    const glm::quat now = math::RotationFromMat3(glm::mat3(World(pose, joint)));
    const glm::quat before = math::RotationFromMat3(glm::mat3(World(animated, joint)));
    return now * glm::inverse(before) * glm::vec3(0, 1, 0);
  }
};

} /* namespace */

TEST_SUITE("FootPlacement") {
  TEST_CASE("Joint names of common rigs are read") {
    using enum anim::BodyPart;
    const std::pair<const char *, anim::BodyPart> names[] = {
        {"mixamorig:Hips", Pelvis},
        {"mixamorig:LeftUpLeg", UpperLeg},
        {"mixamorig:LeftLeg", LowerLeg},
        {"mixamorig:LeftFoot", Foot},
        {"mixamorig:LeftToeBase", None},
        {"mixamorig:LeftShoulder", Shoulder},
        {"mixamorig:LeftArm", UpperArm},
        {"mixamorig:LeftForeArm", LowerArm},
        {"mixamorig:LeftHand", Hand},
        {"mixamorig:LeftHandThumb1", None},
        {"mixamorig:HeadTop_End", None},
        {"mixamorig:Spine2", Spine},
        {"pelvis", Pelvis},
        {"thigh_l", UpperLeg},
        {"calf_l", LowerLeg},
        {"calf_twist_01_l", None},
        {"foot_l", Foot},
        {"ball_l", None},
        {"clavicle_r", Shoulder},
        {"upperarm_r", UpperArm},
        {"lowerarm_r", LowerArm},
        {"ik_foot_l", None},
        {"neck_01", Neck},
        {"head", Head},
        {"J_Bip_L_UpperLeg", UpperLeg},
        {"J_Bip_L_LowerLeg", LowerLeg},
        {"J_Bip_C_Chest", Spine},
        {"shin.R", LowerLeg},
        {"upper_arm.R", UpperArm},
        {"left_hip", UpperLeg},
        {"left_ankle", Foot},
        {"Armature", None},
        {"tail_03", None},
        {"", None},
    };
    for (const auto &[name, part] : names) {
      CAPTURE(name);
      CHECK(anim::ClassifyJoint(name) == part);
    }
    anim::LegJoints legs[2];
    REQUIRE(anim::FindLegs(Biped(), legs) == 2u);
    CHECK(legs[0].hip == kHipL);
    CHECK(legs[0].knee == kKneeL);
    CHECK(legs[1].foot == kFootR);

    /* Rigify splits the bones of a limb. */
    assets::SkeletonAsset split = Biped();
    split.joint_names = {"DEF-spine",  "DEF-thigh.L",    "DEF-thigh.L.001",
                         "DEF-shin.L", "DEF-shin.L.001", "DEF-foot.L",
                         "DEF-toe.L",  "root_l",         "root_r"};
    split.parent_indices = {-1, 0, 1, 2, 3, 4, 5, 0, 0};
    REQUIRE(anim::FindLegs(split, legs) == 1u);
    CHECK(legs[0].hip == 1u);
    CHECK(legs[0].knee == 3u);
    CHECK(legs[0].foot == 5u);
  }

  TEST_CASE("Level ground keeps the animated pose") {
    for (const bool awkward : {false, true}) {
      CAPTURE(awkward);
      Walker walker(awkward);
      walker.Run();
      for (u32 j = 0u; j < kJoints; ++j) {
        CAPTURE(j);
        CHECK(glm::distance(walker.At(j), glm::vec3(walker.World(walker.animated, j)[3])) < 0.02f);
      }
      CHECK(walker.At(kFootL).y == doctest::Approx(kAnkle).epsilon(0.02));
    }
  }

  TEST_CASE("A knee stays where it is animated, wherever the toes point") {
    /* A leg that pushes off: the thigh back, the knee bent, and the heel lifted more and more. */
    for (f32 heel = 0.0f; heel < 1.3f; heel += 0.1f) {
      CAPTURE(heel);
      Walker walker;
      const glm::vec3 across(1, 0, 0);
      walker.animated.joints[kHipL].r = glm::angleAxis(0.3f, across);
      walker.animated.joints[kKneeL].r = glm::angleAxis(0.9f, across);
      walker.animated.joints[kFootL].r = glm::angleAxis(heel, across);
      walker.Run();
      for (const u32 j : {kHipL, kKneeL, kFootL, kToeL})
        CHECK(glm::distance(walker.At(j), glm::vec3(walker.World(walker.animated, j)[3])) < 0.02f);
    }
  }

  TEST_CASE("On a step the higher knee bends to the front and the pelvis stays") {
    for (const bool awkward : {false, true}) {
      CAPTURE(awkward);
      Walker walker(awkward);
      walker.ground.left = 0.25f;
      walker.Run();
      CHECK(walker.At(kFootL).y == doctest::Approx(0.25f + kAnkle).epsilon(0.01));
      CHECK(walker.At(kFootR).y == doctest::Approx(kAnkle).epsilon(0.02));
      CHECK(walker.At(kPelvis).y == doctest::Approx(1.0f).epsilon(0.01));
      CHECK(walker.At(kKneeL).z > 0.15f);
      CHECK(walker.At(kKneeL).x == doctest::Approx(0.1f).epsilon(0.02));
      CHECK(walker.SoleNormal(kFootL).y > 0.9999f);
    }
  }

  TEST_CASE("With one foot over lower ground the pelvis sinks until that foot stands") {
    Walker walker;
    walker.ground.right = -0.2f;
    walker.Run();
    CHECK(walker.At(kFootR).y == doctest::Approx(-0.2f + kAnkle).epsilon(0.02));
    CHECK(walker.At(kFootL).y == doctest::Approx(kAnkle).epsilon(0.02));
    CHECK(walker.At(kPelvis).y == doctest::Approx(0.8f).epsilon(0.01));
    CHECK(walker.At(kKneeL).z > 0.1f);

    /* Ground beyond the reach is a drop, not a place to stand on. */
    walker.ground.right = -2.0f;
    walker.Run();
    CHECK(walker.At(kPelvis).y == doctest::Approx(1.0f).epsilon(0.01));
    CHECK(walker.At(kFootR).y == doctest::Approx(kAnkle).epsilon(0.02));
  }

  TEST_CASE("On a slope the soles lie on the surface") {
    for (const bool awkward : {false, true}) {
      CAPTURE(awkward);
      Walker walker(awkward);
      walker.ground.slope = 0.35f;
      walker.Run();
      const glm::vec3 normal = walker.ground.Normal();
      for (const u32 foot : {kFootL, kFootR}) {
        CHECK(glm::distance(walker.SoleNormal(foot), normal) < 0.01f);
        const glm::vec3 ankle = walker.At(foot);
        const glm::vec3 below(ankle.x, walker.ground.Height(ankle), ankle.z);
        CHECK(glm::dot(ankle - below, normal) == doctest::Approx(kAnkle).epsilon(0.02));
      }
    }
    Walker steep;
    steep.ground.slope = 1.0f;
    steep.placement.max_slope = 0.5f;
    steep.Run();
    CHECK(std::acos(steep.SoleNormal(kFootL).y) == doctest::Approx(0.5f).epsilon(0.02));
  }

  TEST_CASE("The place, the direction and the height of the character do not matter") {
    Walker walker;
    walker.mesh_to_world =
        glm::rotate(glm::translate(glm::mat4(1.0f), {40.0f, 7.0f, -20.0f}), 2.0f, {0, 1, 0});
    walker.ground.left = walker.ground.right = 7.2f;
    walker.Run();
    CHECK(walker.At(kFootL).y == doctest::Approx(7.2f + kAnkle).epsilon(0.001));
    /* Both feet stand higher than the origin, as at the top of a stair, so the pelvis rises. */
    CHECK(walker.At(kPelvis).y == doctest::Approx(8.2f).epsilon(0.001));
  }

  TEST_CASE("Feet reach a new height smoothly") {
    Walker walker;
    walker.Run(10);
    walker.ground.left = walker.ground.right = 0.2f;
    f32 last = walker.At(kFootL).y;
    for (int i = 0; i < 40; ++i) {
      walker.Run(1);
      const f32 now = walker.At(kFootL).y;
      CHECK(now >= last - 1e-4f);
      CHECK(now - last < 0.1f);
      last = now;
    }
    CHECK(last == doctest::Approx(0.2f + kAnkle).epsilon(0.01));
  }

  TEST_CASE("A standing foot stays in place until the body has moved on") {
    Walker walker;
    walker.Run(5);
    const glm::vec3 planted = walker.At(kFootL);
    for (int i = 1; i <= 20; ++i) { /* 0.1 m, slowly */
      walker.mesh_to_world =
          glm::translate(glm::mat4(1.0f), {0.0f, 0.0f, 0.005f * static_cast<f32>(i)});
      walker.Run(1);
      CHECK(glm::distance(walker.At(kFootL), planted) < 0.01f);
    }
    CHECK(walker.At(kPelvis).z == doctest::Approx(0.1f));

    glm::vec3 last = walker.At(kFootL);
    walker.mesh_to_world = glm::translate(glm::mat4(1.0f), {0.0f, 0.0f, 0.3f});
    for (int i = 0; i < 30; ++i) {
      walker.Run(1);
      CHECK(glm::distance(walker.At(kFootL), last) < 0.08f);
      last = walker.At(kFootL);
    }
    CHECK(last.z == doctest::Approx(0.3f).epsilon(0.02));

    Walker carried;
    carried.ground.velocity = {0.3f, 0.0f, 0.0f};
    carried.Run(5);
    for (int i = 1; i <= 120; ++i) { /* a platform takes the character along */
      carried.mesh_to_world =
          glm::translate(glm::mat4(1.0f), {0.3f * kDt * static_cast<f32>(i), 0.0f, 0.0f});
      carried.Run(1);
      CHECK(carried.At(kFootL).x - carried.At(kPelvis).x == doctest::Approx(0.1f).epsilon(0.1));
    }

    Walker sliding;
    sliding.placement.lock_distance = 0.0f;
    sliding.Run(5);
    sliding.mesh_to_world = glm::translate(glm::mat4(1.0f), {0.0f, 0.0f, 0.005f});
    sliding.Run(1);
    CHECK(sliding.At(kFootL).z == doctest::Approx(0.005f).epsilon(0.05));
  }

  TEST_CASE("A foot that steps off joins the animation without a jump") {
    Walker walker;
    const auto swing = [&](f32 angle) {
      walker.animated.joints[kHipL].r = glm::angleAxis(angle, glm::vec3(1, 0, 0));
    };
    swing(0.2f);
    walker.Run(30);
    REQUIRE(walker.placement.feet[0].lock_weight == 1.0f);
    glm::vec3 last = walker.At(kFootL);
    glm::vec3 last_animated(walker.World(walker.animated, kFootL)[3]);
    for (f32 angle = 0.2f; angle > -0.9f; angle -= 0.08f) { /* about 4 m/s */
      swing(angle);
      walker.Run(1);
      const glm::vec3 animated(walker.World(walker.animated, kFootL)[3]);
      CHECK(glm::distance(walker.At(kFootL), last) <
            glm::distance(animated, last_animated) + 0.05f);
      last = walker.At(kFootL);
      last_animated = animated;
    }
  }

  TEST_CASE("Without ground, weight or legs the pose is the animated one") {
    const auto same = [](const Walker &walker) {
      for (u32 j = 0u; j < walker.animated.Size(); ++j) {
        if (walker.pose[j].r != walker.animated[j].r || walker.pose[j].t != walker.animated[j].t)
          return false;
      }
      return true;
    };
    Walker airborne;
    airborne.ground = {.left = 0.2f, .right = 0.1f};
    airborne.Run();
    airborne.ground.present = false;
    airborne.Run();
    CHECK(airborne.At(kFootL).y == doctest::Approx(kAnkle).epsilon(0.02));
    CHECK(airborne.At(kPelvis).y == doctest::Approx(1.0f).epsilon(0.01));

    Walker off;
    off.ground.left = 0.2f;
    off.Run();
    CHECK_FALSE(same(off));
    off.placement.enabled = false;
    off.Run(1);
    CHECK_FALSE(same(off)); /* fades out */
    off.Run(120);
    CHECK(same(off));

    Walker snake;
    for (std::string &name : snake.skeleton.joint_names)
      name = "tail";
    snake.ground.left = 0.2f;
    snake.Run();
    CHECK(same(snake));
  }

  TEST_CASE("UpdateAnimation places the feet of an entity whose mesh is drawn turned") {
    ecs::World world;
    const ecs::Entity entity = world.Create();
    auto &transform = ecs::AddTransform(world, entity);
    transform.position = {2.0f, 0.0f, 0.0f};
    world.Add<ecs::AnimatorComponent>(entity);
    auto &skeleton = world.Add<ecs::SkeletonComponent>(entity);
    skeleton.skeleton = Biped();
    skeleton.mesh_to_entity = glm::rotate(glm::mat4(1.0f), 3.14159265f, glm::vec3(0, 1, 0));
    world.Add<ecs::FootPlacementComponent>(entity);
    world::UpdateTransforms(world, 1u);

    /* Steps at x = 2: the turned mesh has its left foot on the side of lower x. */
    struct Split {
      static bool Cast(const void *, const ecs::World &, ecs::Entity, const glm::vec3 &origin, f32,
                       anim::GroundHit &hit) {
        hit.point = {origin.x, origin.x < 2.0f ? 0.2f : 0.0f, origin.z};
        return true;
      }
    };
    const anim::GroundQuery query{.cast = &Split::Cast};
    for (int i = 0; i < 60; ++i)
      anim::UpdateAnimation(world, kDt, nullptr, &query);
    const auto &result = world.Get<ecs::SkeletonComponent>(entity);
    const auto height = [&](u32 joint) {
      return (result.current_palette[joint] *
              glm::inverse(result.skeleton.inverse_bind_matrices[joint]))[3]
          .y;
    };
    CHECK(height(kFootL) == doctest::Approx(0.2f + kAnkle).epsilon(0.01));
    CHECK(height(kFootR) == doctest::Approx(kAnkle).epsilon(0.02));

    anim::UpdateAnimation(world, kDt);
    CHECK(height(kFootL) == doctest::Approx(kAnkle)); /* no query, no placement */
  }
}
