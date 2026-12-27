#include <doctest.h>

#include <mosaic/animation/anim_graph.hpp>
#include <mosaic/animation/anim_graph_builder.hpp>
#include <mosaic/animation/animation_system.hpp>
#include <mosaic/animation/components.hpp>
#include <mosaic/animation/ik.hpp>
#include <mosaic/animation/montage.hpp>
#include <mosaic/animation/pose.hpp>
#include <mosaic/assets/skeleton.hpp>
#include <mosaic/ecs/command_buffer.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/resource_context.hpp>
#include <mosaic/ecs/system_context.hpp>
#include <mosaic/ecs/system_scheduler.hpp>
#include <mosaic/ecs/world.hpp>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using namespace mosaic;
namespace anim = mosaic::animation;

namespace {

/* Programmatic humanoid-like skeleton:
   0: pelvis     (parent -1, local t = (0, 1.0, 0))
   1: left_hip   (parent 0,  local t = (-0.15, 0.0, 0.0))
   2: left_knee  (parent 1,  local t = (0.0, -0.5, 0.0))
   3: left_ankle (parent 2,  local t = (0.0, -0.5, 0.0))
   4: right_hip  (parent 0,  local t = (0.15, 0.0, 0.0))
   5: right_knee (parent 4,  local t = (0.0, -0.5, 0.0))
   6: right_ankle(parent 5,  local t = (0.0, -0.5, 0.0))
   7: spine      (parent 0,  local t = (0.0, 0.5, 0.0))
   8: head       (parent 7,  local t = (0.0, 0.3, 0.0))
   9: shoulder   (parent 7,  local t = (0.25, 0.1, 0.0))
  10: elbow      (parent 9,  local t = (0.35, 0.0, 0.0))
  11: wrist      (parent 10, local t = (0.35, 0.0, 0.0))
  12: hand       (parent 11, local t = (0.15, 0.0, 0.0)) */
constexpr u32 kPelvis = 0;
constexpr u32 kLeftHip = 1;
constexpr u32 kLeftKnee = 2;
constexpr u32 kLeftAnkle = 3;
constexpr u32 kRightHip = 4;
constexpr u32 kRightKnee = 5;
constexpr u32 kRightAnkle = 6;
constexpr u32 kHead = 8;
constexpr u32 kShoulder = 9;
constexpr u32 kElbow = 10;
constexpr u32 kWrist = 11;
constexpr u32 kHand = 12;
constexpr u32 kJointCount = 13;

assets::SkeletonAsset MakeCharacterSkeleton() {
  assets::SkeletonAsset skel{};
  skel.joint_names = {"pelvis",     "left_hip",    "left_knee", "left_ankle", "right_hip",
                      "right_knee", "right_ankle", "spine",     "head",       "shoulder",
                      "elbow",      "wrist",       "hand"};
  skel.parent_indices = {-1, 0, 1, 2, 0, 4, 5, 0, 7, 7, 9, 10, 11};
  const std::vector<glm::vec3> offsets = {
      {0.0f, 1.0f, 0.0f},  {-0.15f, 0.0f, 0.0f}, {0.0f, -0.5f, 0.0f}, {0.0f, -0.5f, 0.0f},
      {0.15f, 0.0f, 0.0f}, {0.0f, -0.5f, 0.0f},  {0.0f, -0.5f, 0.0f}, {0.0f, 0.5f, 0.0f},
      {0.0f, 0.3f, 0.0f},  {0.25f, 0.1f, 0.0f},  {0.35f, 0.0f, 0.0f}, {0.35f, 0.0f, 0.0f},
      {0.15f, 0.0f, 0.0f},
  };

  skel.local_bind_poses.resize(kJointCount, glm::mat4(1.0f));
  skel.inverse_bind_matrices.resize(kJointCount, glm::mat4(1.0f));
  std::vector<glm::mat4> model_bind(kJointCount, glm::mat4(1.0f));
  for (u32 i = 0; i < kJointCount; ++i) {
    skel.local_bind_poses[i] = glm::translate(glm::mat4(1.0f), offsets[i]);
    const i32 p = skel.parent_indices[i];
    model_bind[i] = p >= 0 ? model_bind[static_cast<u32>(p)] * skel.local_bind_poses[i]
                           : skel.local_bind_poses[i];
    skel.inverse_bind_matrices[i] = glm::inverse(model_bind[i]);
  }
  skel.global_inverse = glm::mat4(1.0f);
  return skel;
}

anim::Pose MakeCharacterBindPose(const assets::SkeletonAsset &skel) {
  anim::Pose pose{};
  pose.Resize(skel.JointCount());
  for (u32 i = 0; i < skel.JointCount(); ++i) {
    pose[i].t = glm::vec3(skel.local_bind_poses[i][3]);
    pose[i].r = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
    pose[i].s = glm::vec3(1.0f);
  }
  return pose;
}

std::vector<glm::mat4> ComputeModelTransforms(const assets::SkeletonAsset &skel,
                                              const anim::Pose &pose) {
  const u32 n = skel.JointCount();
  std::vector<glm::mat4> m(n, glm::mat4(1.0f));
  for (u32 i = 0; i < n; ++i) {
    const glm::mat4 local = anim::Compose(pose[i]);
    const i32 p = skel.parent_indices[i];
    m[i] = p >= 0 ? m[static_cast<u32>(p)] * local : local;
  }
  return m;
}

bool IsPoseFinite(const anim::Pose &pose) {
  for (u32 i = 0; i < pose.Size(); ++i) {
    const auto &j = pose[i];
    if (!std::isfinite(j.t.x) || !std::isfinite(j.t.y) || !std::isfinite(j.t.z))
      return false;
    if (!std::isfinite(j.r.w) || !std::isfinite(j.r.x) || !std::isfinite(j.r.y) ||
        !std::isfinite(j.r.z))
      return false;
    if (!std::isfinite(j.s.x) || !std::isfinite(j.s.y) || !std::isfinite(j.s.z))
      return false;
  }
  return true;
}

bool IsPaletteFinite(const std::vector<glm::mat4> &palette) {
  for (const glm::mat4 &mat : palette) {
    for (int col = 0; col < 4; ++col) {
      for (int row = 0; row < 4; ++row) {
        if (!std::isfinite(mat[col][row]))
          return false;
      }
    }
  }
  return true;
}

assets::AnimationClip MakeSimpleClip(const char *name, f32 duration) {
  assets::AnimationClip clip{};
  clip.name = name;
  clip.duration = duration;
  assets::JointTrack track{};
  track.joint_index = kPelvis;
  track.pos_times = {0.0f, duration};
  track.positions = {{0.0f, 1.0f, 0.0f}, {0.0f, 1.0f, 0.0f}};
  clip.tracks.push_back(std::move(track));
  return clip;
}

} /* namespace */

TEST_SUITE("AnimationIkAndMontage") {

  TEST_CASE("IK solvers: TwoBoneIK, LookAt, FABRIK, FootIK accuracy and zero-NaN stability") {
    const auto skel = MakeCharacterSkeleton();

    SUBCASE("SolveTwoBoneIK reaches target cleanly with zero NaNs") {
      auto pose = MakeCharacterBindPose(skel);
      const glm::vec3 target(-0.15f, 0.25f, 0.25f);
      const glm::vec3 pole(-0.15f, 0.5f, 1.0f);

      anim::SolveTwoBoneIK(skel, pose, kLeftHip, kLeftKnee, kLeftAnkle, target, pole, 1.0f);
      REQUIRE(IsPoseFinite(pose));
      const auto model = ComputeModelTransforms(skel, pose);
      const glm::vec3 ankle_pos(model[kLeftAnkle][3]);
      CHECK(glm::length(ankle_pos - target) < 0.02f);
    }

    SUBCASE("SolveLookAt aligns joint forward vector and respects max_angle_rad") {
      auto pose = MakeCharacterBindPose(skel);
      /* Target ahead and to the right within cone */
      const glm::vec3 target(1.0f, 1.8f, 2.0f);
      anim::SolveLookAt(skel, pose, kHead, target, glm::vec3(0.0f, 0.0f, 1.0f), 1.0f, 1.22173048f);
      REQUIRE(IsPoseFinite(pose));
      const auto model = ComputeModelTransforms(skel, pose);
      const glm::vec3 head_pos(model[kHead][3]);
      const glm::vec3 desired = glm::normalize(target - head_pos);
      const glm::vec3 aimed = glm::normalize(glm::mat3(model[kHead]) * glm::vec3(0.0f, 0.0f, 1.0f));
      CHECK(glm::dot(aimed, desired) > 0.99f);

      /* Target directly behind should clamp to max_angle_rad */
      auto clamped_pose = MakeCharacterBindPose(skel);
      const f32 max_rad = 0.6f;
      anim::SolveLookAt(skel, clamped_pose, kHead, glm::vec3(0.0f, 1.8f, -5.0f),
                        glm::vec3(0.0f, 0.0f, 1.0f), 1.0f, max_rad);
      REQUIRE(IsPoseFinite(clamped_pose));
      const glm::vec3 clamped_dir =
          glm::normalize(clamped_pose[kHead].r * glm::vec3(0.0f, 0.0f, 1.0f));
      const f32 angle =
          std::acos(std::clamp(glm::dot(clamped_dir, glm::vec3(0.0f, 0.0f, 1.0f)), -1.0f, 1.0f));
      CHECK(angle <= max_rad + 1e-3f);
    }

    SUBCASE("SolveFABRIK converges arm chain in world space with zero NaNs") {
      auto pose = MakeCharacterBindPose(skel);
      const glm::mat4 world_xform = glm::translate(glm::mat4(1.0f), glm::vec3(3.0f, 0.0f, -2.0f));
      const glm::vec3 world_target(3.55f, 1.95f, -1.65f);

      anim::FabrikConfig cfg{};
      cfg.chain_joints = {kShoulder, kElbow, kWrist, kHand};
      cfg.target_world = world_target;
      cfg.max_iterations = 20u;
      cfg.tolerance = 0.005f;
      cfg.weight = 1.0f;

      const bool solved = anim::SolveFABRIK(skel, pose, world_xform, cfg);
      REQUIRE(solved);
      REQUIRE(IsPoseFinite(pose));
      const auto model = ComputeModelTransforms(skel, pose);
      const glm::vec3 hand_world(world_xform * model[kHand][3]);
      CHECK(glm::length(hand_world - world_target) < 0.03f);
    }

    SUBCASE("SolveFootIK plants feet and lowers pelvis when reaching below bind") {
      auto pose = MakeCharacterBindPose(skel);
      anim::FootIKRunState foot_state{};
      const glm::vec3 left_tgt(-0.15f, 0.15f, 0.1f);
      const glm::vec3 right_tgt(0.15f, -0.10f, 0.0f);
      const glm::vec3 pole(0.0f, 0.0f, 1.0f);

      anim::SolveFootIK(skel, pose, kLeftHip, kLeftKnee, kLeftAnkle, kRightHip, kRightKnee,
                        kRightAnkle, left_tgt, right_tgt, pole, 1.0f, 0.15f, -0.10f, 0.25f, 8.0f,
                        foot_state, 0.016f, glm::mat4(1.0f));
      REQUIRE(IsPoseFinite(pose));
      /* Pelvis should lower slightly so the right leg can reach y = -0.10. */
      CHECK(pose[kPelvis].t.y < 1.0f);
      const auto model = ComputeModelTransforms(skel, pose);
      const glm::vec3 right_ankle(model[kRightAnkle][3]);
      CHECK(glm::length(right_ankle - right_tgt) < 0.05f);
    }
  }

  TEST_CASE("Montage notifies: one-shot firing, exact timing, looping re-fire, and StopMontage "
            "blend-out") {
    anim::AnimGraphContext ctx{};
    const std::vector<assets::AnimationClip> clips = {
        MakeSimpleClip("AttackSwing", 1.0f),
        MakeSimpleClip("RunCycle", 0.8f),
    };

    SUBCASE("One-shot montage fires notifies once at exact trigger times") {
      anim::PlayMontage(ctx, "upper_body", "AttackSwing", 0.05f, 0.1f, 1.0f, false);
      anim::AddMontageNotify(ctx, "upper_body", "swing_start", 0.25f);
      anim::AddMontageNotify(ctx, "upper_body", "hit_frame", 0.60f);

      std::vector<anim::AnimNotify> events;

      /* Advance to 0.20s: neither notify crossed yet. */
      anim::TickMontages(ctx, 0.20f, clips);
      events = std::exchange(ctx.notifies, {});
      CHECK(events.empty());

      /* Advance to 0.30s: swing_start fires once. */
      anim::TickMontages(ctx, 0.10f, clips);
      events = std::exchange(ctx.notifies, {});
      REQUIRE(events.size() == 1u);
      CHECK(events[0].slot == "upper_body");
      CHECK(events[0].clip == "AttackSwing");
      CHECK(events[0].name == "swing_start");
      CHECK(events[0].time == doctest::Approx(0.25f));
      events.clear();

      /* Advance to 0.50s: swing_start must NOT fire again. */
      anim::TickMontages(ctx, 0.20f, clips);
      events = std::exchange(ctx.notifies, {});
      CHECK(events.empty());

      /* Advance to 0.70s: hit_frame fires once. */
      anim::TickMontages(ctx, 0.20f, clips);
      events = std::exchange(ctx.notifies, {});
      REQUIRE(events.size() == 1u);
      CHECK(events[0].name == "hit_frame");
      CHECK(events[0].time == doctest::Approx(0.60f));
      events.clear();

      /* Subsequent drain is empty. */
      events = std::exchange(ctx.notifies, {});
      CHECK(events.empty());
    }

    SUBCASE("Looping montage resets and re-fires notifies on each loop wrap") {
      anim::PlayMontage(ctx, "locomotion", "RunCycle", 0.0f, 0.1f, 1.0f, true);
      anim::AddMontageNotify(ctx, "locomotion", "foot_left", 0.20f);
      anim::AddMontageNotify(ctx, "locomotion", "foot_right", 0.65f);

      std::vector<anim::AnimNotify> events;

      /* Loop 1: 0.0 -> 0.50 crosses foot_left (0.20). */
      anim::TickMontages(ctx, 0.50f, clips);
      /* Cross loop boundary: 0.50 -> 1.10 (wraps to 0.30):
         should fire foot_right (0.65) before wrap, reset, and fire foot_left
         (0.20) in loop 2. */
      anim::TickMontages(ctx, 0.60f, clips);

      events = std::exchange(ctx.notifies, {});
      REQUIRE(events.size() == 3u);
      CHECK(events[0].name == "foot_left");
      CHECK(events[0].time == doctest::Approx(0.20f));
      CHECK(events[1].name == "foot_right");
      CHECK(events[1].time == doctest::Approx(0.65f));
      CHECK(events[2].name == "foot_left");
      CHECK(events[2].time == doctest::Approx(0.20f));
    }

    SUBCASE("StopMontage blends out cleanly and preserves emitted notifies") {
      anim::PlayMontage(ctx, "upper_body", "AttackSwing", 0.05f, 0.20f, 1.0f, false);
      anim::AddMontageNotify(ctx, "upper_body", "swing_start", 0.10f);
      CHECK(anim::IsMontagePlaying(ctx, "upper_body"));

      anim::TickMontages(ctx, 0.15f, clips);
      anim::StopMontage(ctx, "upper_body", 0.20f);
      CHECK_FALSE(anim::IsMontagePlaying(ctx, "upper_body"));

      /* Halfway through blend-out: slot still active while blending out. */
      anim::TickMontages(ctx, 0.10f, clips);
      CHECK(ctx.montage_slots.size() == 1u);

      /* Finish blend-out: slot becomes inactive, pending notify still drained. */
      anim::TickMontages(ctx, 0.15f, clips);
      std::vector<anim::AnimNotify> events;
      events = std::exchange(ctx.notifies, {});
      REQUIRE(events.size() == 1u);
      CHECK(events[0].name == "swing_start");
      /* The finished slot is gone; its notify outlived it. */
      CHECK(ctx.montage_slots.empty());
    }
  }

  TEST_CASE("Clip events and montage cues share one notify stream and one delegate list") {
    std::vector<assets::AnimationClip> clips = {MakeSimpleClip("AttackSwing", 1.0f)};
    clips[0].events.push_back({0.10f, "whoosh", "sword"});

    anim::AnimGraphContext ctx{};
    std::vector<std::string> heard;
    const u32 id =
        ctx.OnNotify("", [&heard](const anim::AnimNotify &n) { heard.push_back(n.name); });
    anim::PlayMontage(ctx, "upper_body", "AttackSwing", 0.0f, 0.1f, 1.0f, false);
    anim::AddMontageNotify(ctx, "upper_body", "hit_frame", 0.15f);
    anim::TickMontages(ctx, 0.20f, clips);

    REQUIRE(ctx.notifies.size() == 2u);
    CHECK(ctx.notifies[0].name == "whoosh");
    CHECK(ctx.notifies[0].payload == "sword");
    CHECK(ctx.notifies[0].slot == "upper_body");
    CHECK(ctx.notifies[1].name == "hit_frame");
    CHECK(ctx.notifies[1].payload.empty());
    CHECK(heard == std::vector<std::string>{"whoosh", "hit_frame"});

    ctx.RemoveNotifyDelegate(id);
    CHECK(ctx.NotifyDelegateCount() == 0u);
  }

  TEST_CASE("Montage: a missing clip ends it, and notify callbacks may edit slots and delegates") {
    const std::vector<assets::AnimationClip> clips = {MakeSimpleClip("AttackSwing", 1.0f)};
    anim::AnimGraphContext ctx{};
    anim::PlayMontage(ctx, "upper_body", "NoSuchClip");
    anim::TickMontages(ctx, 0.1f, clips);
    CHECK_FALSE(anim::IsMontagePlaying(ctx, "upper_body"));

    int first = 0;
    int second = 0;
    u32 id = 0u;
    id = ctx.OnNotify("", [&](const anim::AnimNotify &) {
      ctx.RemoveNotifyDelegate(id);
      /* New slots reallocate the slot list the notify came from. */
      for (int i = 0; i < 16; ++i)
        anim::PlayMontage(ctx, "slot" + std::to_string(i), "AttackSwing");
      ++first;
    });
    ctx.OnNotify("", [&](const anim::AnimNotify &) { ++second; });
    anim::PlayMontage(ctx, "upper_body", "AttackSwing", 0.0f, 0.1f);
    anim::AddMontageNotify(ctx, "upper_body", "one", 0.1f);
    anim::AddMontageNotify(ctx, "upper_body", "two", 0.2f);
    anim::TickMontages(ctx, 0.3f, clips);
    CHECK(first == 1);
    CHECK(second == 2);
    CHECK(ctx.NotifyDelegateCount() == 1u);
    CHECK(anim::IsMontagePlaying(ctx, "slot15"));
  }

  TEST_CASE("Montage: a negative rate ends at the clip's start, or wraps when looping") {
    const std::vector<assets::AnimationClip> clips = {MakeSimpleClip("AttackSwing", 1.0f)};
    anim::AnimGraphContext ctx{};
    anim::PlayMontage(ctx, "once", "AttackSwing", 0.0f, 0.1f, -1.0f);
    anim::PlayMontage(ctx, "loop", "AttackSwing", 0.0f, 0.1f, -1.0f, true);
    anim::TickMontages(ctx, 0.25f, clips);
    anim::TickMontages(ctx, 0.25f, clips);
    CHECK_FALSE(anim::IsMontagePlaying(ctx, "once"));
    REQUIRE(ctx.montage_slots.size() == 1u);
    CHECK(ctx.montage_slots[0].time == doctest::Approx(0.5f));
  }

  TEST_CASE("AnimGraph FootIK, LookAt, and Fabrik nodes solve through AnimatorSystem") {
    anim::AnimGraphBuilder builder;
    builder.Vec3("left_foot", {-0.15f, 0.15f, 0.0f})
        .Vec3("right_foot", {0.15f, 0.0f, 0.0f})
        .Vec3("look", {1.0f, 1.8f, 2.0f})
        .Vec3("hand", {0.6f, 1.9f, 0.4f});
    const auto feet = builder.FootIK({.input = builder.RefPose(),
                                      .left_a = "left_hip",
                                      .left_b = "left_knee",
                                      .left_c = "left_ankle",
                                      .right_a = "right_hip",
                                      .right_b = "right_knee",
                                      .right_c = "right_ankle",
                                      .target_var = "left_foot",
                                      .target_var2 = "right_foot"});
    const auto look = builder.LookAt(
        {.input = feet, .joint = "head", .target_var = "look", .max_angle_rad = 1.22173048f});
    const auto reach = builder.Fabrik({.input = look,
                                       .chain_joints = {"shoulder", "elbow", "wrist", "hand"},
                                       .target_var = "hand",
                                       .max_iterations = 20u});
    auto asset = std::move(builder).Build(reach);
    REQUIRE(asset.has_value());
    auto def = anim::Compile(*asset);
    REQUIRE(def.has_value());

    ecs::World world;
    const ecs::Entity e = world.Create();
    world.Add<ecs::SkeletonComponent>(e).skeleton = MakeCharacterSkeleton();
    world.Add<ecs::AnimatorComponent>(e);
    auto &gc = world.Add<ecs::AnimationGraphComponent>(e);
    gc.def = std::make_shared<const anim::AnimGraphDef>(std::move(*def));
    gc.loaded = true;
    gc.context.character_world = glm::translate(glm::mat4(1.0f), glm::vec3(5.0f, 0.0f, 2.0f));

    ecs::SystemScheduler scheduler;
    REQUIRE(scheduler.Register(std::make_unique<anim::AnimatorSystem>()).has_value());
    REQUIRE(scheduler.Register(std::make_unique<anim::RootMotionSystem>()).has_value());
    REQUIRE(scheduler.Build().has_value());
    ecs::ResourceContext resources;
    ecs::CommandBuffer cmd;
    ecs::SystemContext ctx{&world, cmd, resources, 0.016f, 0.016f};
    REQUIRE(
        scheduler.Run(ecs::SystemDomain::Simulation, ecs::SystemPhase::Update, ctx).has_value());

    const auto &skel = world.Get<ecs::SkeletonComponent>(e);
    const auto &context = world.Get<ecs::AnimationGraphComponent>(e).context;
    REQUIRE(context.output.Size() == kJointCount);
    REQUIRE(IsPoseFinite(context.output));
    REQUIRE(skel.current_palette.size() == kJointCount);
    REQUIRE(IsPaletteFinite(skel.current_palette));
    const auto model = ComputeModelTransforms(skel.skeleton, context.output);

    CHECK(context.foot_ik.left.locked);
    CHECK(glm::length(context.foot_ik.left.plant_pos - glm::vec3(4.85f, 0.15f, 2.0f)) < 0.05f);
    CHECK(glm::length(glm::vec3(model[kLeftAnkle][3]) - glm::vec3(-0.15f, 0.15f, 0.0f)) < 0.05f);

    const glm::vec3 desired =
        glm::normalize(glm::vec3(1.0f, 1.8f, 2.0f) - glm::vec3(model[kHead][3]));
    const glm::vec3 actual = glm::normalize(glm::mat3(model[kHead]) * glm::vec3(0.0f, 0.0f, 1.0f));
    CHECK(glm::dot(actual, desired) > 0.98f);
    CHECK(glm::length(glm::vec3(model[kHand][3]) - glm::vec3(0.6f, 1.9f, 0.4f)) < 0.05f);
  }

} /* TEST_SUITE("AnimationIkAndMontage") */
