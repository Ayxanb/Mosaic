#include <doctest.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#include <mosaic/animation/anim_graph.hpp>
#include <mosaic/animation/components.hpp>
#include <mosaic/animation/ik.hpp>
#include <mosaic/animation/locomotion.hpp>
#include <mosaic/animation/pose.hpp>
#include <mosaic/assets/skeleton.hpp>
#include <mosaic/ecs/command_buffer.hpp>
#include <mosaic/ecs/resource_context.hpp>
#include <mosaic/ecs/system_context.hpp>
#include <mosaic/ecs/world.hpp>

namespace {

mosaic::assets::SkeletonAsset MakeChainSkeleton(u32 joints, f32 seg_len) {
  mosaic::assets::SkeletonAsset skel{};
  skel.joint_names.resize(joints);
  skel.parent_indices.resize(joints, -1);
  skel.local_bind_poses.resize(joints, glm::mat4(1.0f));
  skel.inverse_bind_matrices.resize(joints, glm::mat4(1.0f));
  for (u32 i = 0; i < joints; ++i) {
    skel.joint_names[i] = "j" + std::to_string(i);
    skel.parent_indices[i] = i == 0 ? -1 : static_cast<i32>(i - 1);
    if (i > 0) {
      skel.local_bind_poses[i][3] = glm::vec4(0.0f, seg_len, 0.0f, 1.0f);
    }
  }
  return skel;
}

mosaic::animation::Pose MakeChainBindPose(u32 joints, f32 seg_len) {
  mosaic::animation::Pose pose{};
  pose.joints.resize(joints);
  for (u32 i = 0; i < joints; ++i) {
    pose[i].t = i == 0 ? glm::vec3(0.0f) : glm::vec3(0.0f, seg_len, 0.0f);
    pose[i].r = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
    pose[i].s = glm::vec3(1.0f);
  }
  return pose;
}

glm::vec3 ComputeJointModelPos(const mosaic::assets::SkeletonAsset &skel,
                               const mosaic::animation::Pose &pose, u32 joint) {
  const u32 n = skel.JointCount();
  std::vector<glm::mat4> m(n, glm::mat4(1.0f));
  for (u32 i = 0; i < n; ++i) {
    const glm::mat4 local = mosaic::animation::Compose(pose[i]);
    const i32 p = skel.parent_indices[i];
    m[i] = p >= 0 ? m[static_cast<u32>(p)] * local : local;
  }
  return glm::vec3(m[joint][3]);
}

} /* namespace */

TEST_SUITE("LocomotionAndIK") {

  TEST_CASE("SolveFABRIK converges a 4-bone chain to reachable target") {
    const auto skel = MakeChainSkeleton(4, 1.0f);
    auto pose = MakeChainBindPose(4, 1.0f);
    const glm::vec3 target(1.5f, 1.8f, 0.4f);

    mosaic::animation::FabrikConfig cfg{};
    cfg.chain_joints = {0, 1, 2, 3};
    cfg.target_world = target;
    cfg.max_iterations = 16;
    cfg.tolerance = 0.005f;
    cfg.weight = 1.0f;

    const bool ok = mosaic::animation::SolveFABRIK(skel, pose, glm::mat4(1.0f), cfg);
    CHECK(ok);
    const glm::vec3 end_pos = ComputeJointModelPos(skel, pose, 3);
    CHECK(glm::length(end_pos - target) < 0.05f);

    /* Zero weight leaves pose untouched. */
    auto untouched = MakeChainBindPose(4, 1.0f);
    cfg.weight = 0.0f;
    (void)mosaic::animation::SolveFABRIK(skel, untouched, glm::mat4(1.0f), cfg);
    const glm::vec3 orig_end = ComputeJointModelPos(skel, untouched, 3);
    CHECK(glm::length(orig_end - glm::vec3(0.0f, 3.0f, 0.0f)) < 1e-4f);
  }

  TEST_CASE("SolveLookAt respects max_angle_rad cone clamp") {
    const auto skel = MakeChainSkeleton(2, 1.0f);
    auto pose = MakeChainBindPose(2, 1.0f);
    const f32 max_ang = 0.5f;
    /* Target directly behind (-Z when forward is +Z). */
    mosaic::animation::SolveLookAt(skel, pose, 1, glm::vec3(0.0f, 1.0f, -5.0f),
                                   glm::vec3(0.0f, 0.0f, 1.0f), 1.0f, max_ang);
    const glm::vec3 aimed = glm::normalize(pose[1].r * glm::vec3(0.0f, 0.0f, 1.0f));
    const f32 angle =
        std::acos(std::clamp(glm::dot(aimed, glm::vec3(0.0f, 0.0f, 1.0f)), -1.0f, 1.0f));
    CHECK(angle <= max_ang + 1e-3f);
  }

  TEST_CASE("LocomotionSystem damps speed and drives AnimGraph parameters") {
    mosaic::ecs::World world;
    mosaic::ecs::CommandBuffer cmd;
    mosaic::ecs::ResourceContext res;

    const auto e = world.Create();
    world.Add<mosaic::animation::LocomotionComponent>(e);
    world.Add<mosaic::ecs::AnimationGraphComponent>(e);

    auto &loco = world.Get<mosaic::animation::LocomotionComponent>(e);
    loco.velocity = glm::vec3(0.0f, 2.5f, 4.0f);
    loco.grounded = false;
    loco.crouching = true;
    loco.jump_requested = true;

    mosaic::animation::AnimGraphDef def;
    def.variables.push_back({"speed", mosaic::animation::VarType::Float});
    def.variables.push_back({"vertical_speed", mosaic::animation::VarType::Float});
    def.variables.push_back({"grounded", mosaic::animation::VarType::Bool});
    def.variables.push_back({"crouching", mosaic::animation::VarType::Bool});
    def.variables.push_back({"jump", mosaic::animation::VarType::Trigger});

    auto &ag = world.Get<mosaic::ecs::AnimationGraphComponent>(e);
    ag.context.Init(def);

    mosaic::animation::LocomotionSystem sys;
    mosaic::ecs::SystemContext ctx{&world, cmd, res, 0.1f};
    sys.Execute(ctx);

    CHECK(loco.smoothed_speed > 1.0f);
    CHECK(loco.smoothed_speed < 4.0f);
    CHECK_FALSE(loco.jump_requested);
    CHECK(ag.context.GetFloat("speed") == doctest::Approx(loco.smoothed_speed));
    CHECK(ag.context.GetFloat("vertical_speed") == doctest::Approx(2.5f));
    CHECK_FALSE(ag.context.GetBool("grounded"));
    CHECK(ag.context.GetBool("crouching"));
    CHECK(ag.context.IsTriggerSet("jump"));
  }

  TEST_CASE("LocomotionSystem measures headings from the -Z forward axis") {
    constexpr f32 kHalfPi = 1.57079633f;
    mosaic::ecs::World world;
    mosaic::ecs::CommandBuffer cmd;
    mosaic::ecs::ResourceContext res;
    const auto e = world.Create();
    auto &loco = world.Add<mosaic::animation::LocomotionComponent>(e);
    mosaic::animation::LocomotionSystem sys;
    mosaic::ecs::SystemContext ctx{&world, cmd, res, 0.1f};

    loco.velocity = glm::vec3(0.0f, 0.0f, -3.0f); /* straight ahead at yaw zero */
    sys.Execute(ctx);
    CHECK(loco.move_angle_rad == doctest::Approx(0.0f));

    loco.velocity = glm::vec3(-3.0f, 0.0f, 0.0f); /* to the left: positive */
    sys.Execute(ctx);
    CHECK(loco.move_angle_rad == doctest::Approx(kHalfPi));
  }

} /* TEST_SUITE("LocomotionAndIK") */
