#include <doctest.h>

#include <mosaic/animation/anim_graph.hpp>
#include <mosaic/animation/clip_sampling.hpp>
#include <mosaic/animation/ik.hpp>
#include <mosaic/animation/pose.hpp>

#include <glm/gtc/quaternion.hpp>

/* Layers + masks + additive pose ops, and the IK solvers: a masked layer
   overrides only its sub-tree, additive adds a fraction of a delta, two-bone IK
   reaches a target, and LookAt aims a joint. */

using namespace mosaic;
namespace anim = mosaic::animation;

namespace {

/* Two-joint chain root->child along +X by default. */
assets::SkeletonAsset TwoJoint() {
  assets::SkeletonAsset s;
  s.joint_names = {"root", "child"};
  s.parent_indices = {-1, 0};
  s.local_bind_poses = {glm::mat4(1.0f), glm::mat4(1.0f)};
  s.inverse_bind_matrices = {glm::mat4(1.0f), glm::mat4(1.0f)};
  s.global_inverse = glm::mat4(1.0f);
  return s;
}

/* Clip holding both joints at +x on X. */
assets::AnimationClip BothAt(const char *name, f32 x) {
  assets::AnimationClip c;
  c.name = name;
  c.duration = 1.0f;
  for (u32 j = 0; j < 2; ++j) {
    assets::JointTrack t;
    t.joint_index = j;
    t.pos_times = {0.0f};
    t.positions = {{x, 0, 0}};
    c.tracks.push_back(std::move(t));
  }
  return c;
}

/* Compose model-space joint positions from a pose (identity node_prefix). */
glm::vec3 WorldPos(const assets::SkeletonAsset &skel, const anim::Pose &pose, u32 j) {
  glm::mat4 m(1.0f);
  std::vector<u32> chain;
  for (i32 k = static_cast<i32>(j); k >= 0; k = skel.parent_indices[static_cast<u32>(k)])
    chain.push_back(static_cast<u32>(k));
  for (auto it = chain.rbegin(); it != chain.rend(); ++it)
    m = m * anim::Compose(pose[*it]);
  return glm::vec3(m[3]);
}

} /* namespace */

TEST_CASE("Pose: BlendMasked respects per-joint mask weights") {
  anim::Pose base, over, out;
  base.joints = {{glm::vec3(0), {}, glm::vec3(1)}, {glm::vec3(0), {}, glm::vec3(1)}};
  over.joints = {{glm::vec3(5, 0, 0), {}, glm::vec3(1)}, {glm::vec3(5, 0, 0), {}, glm::vec3(1)}};
  const std::vector<f32> mask = {0.0f, 1.0f}; /* only joint 1 */
  anim::BlendMasked(out, base, over, 1.0f, &mask);
  CHECK(out[0].t.x == doctest::Approx(0.0f));
  CHECK(out[1].t.x == doctest::Approx(5.0f));
}

TEST_CASE("Pose: MakeAdditive + ApplyAdditive round-trips at weight 1") {
  anim::Pose pose, ref, delta, out;
  pose.joints = {{glm::vec3(3, 0, 0), glm::angleAxis(0.5f, glm::vec3(0, 1, 0)), glm::vec3(1)}};
  ref.joints = {{glm::vec3(0, 0, 0), glm::quat(1, 0, 0, 0), glm::vec3(1)}};
  anim::MakeAdditive(delta, pose, ref);
  anim::ApplyAdditive(out, ref, delta, 1.0f, nullptr); /* ref + (pose-ref) == pose */
  CHECK(out[0].t.x == doctest::Approx(3.0f));
  CHECK(glm::degrees(glm::angle(glm::normalize(out[0].r))) ==
        doctest::Approx(glm::degrees(glm::angle(glm::normalize(pose[0].r)))).epsilon(0.01));
}

TEST_CASE("AnimGraph: LayeredBlend overrides only the masked sub-tree") {
  anim::AnimGraphAsset a;
  a.masks.push_back({"upper", 0.0f, {{"child", 1.0f, false}}});
  a.nodes.resize(4);
  a.nodes[0].kind = anim::NodeKind::ClipSampler;
  a.nodes[0].clip = "Base";
  a.nodes[1].kind = anim::NodeKind::ClipSampler;
  a.nodes[1].clip = "Over";
  a.nodes[2].kind = anim::NodeKind::LayeredBlend;
  a.nodes[2].inputs = {0, 1};
  a.nodes[2].layers = {{"upper", "", false}};
  a.nodes[3].kind = anim::NodeKind::Result;
  a.nodes[3].inputs = {2};
  a.result_node = 3;

  auto compiled = anim::Compile(a);
  REQUIRE(compiled.has_value());
  anim::AnimGraphDef def = std::move(*compiled);
  anim::AnimGraphContext ctx;
  ctx.Init(def);
  const auto skel = TwoJoint();
  const std::vector<assets::AnimationClip> clips = {BothAt("Base", 0.0f), BothAt("Over", 5.0f)};

  anim::Evaluate(def, ctx, skel, clips, 0.0f);
  CHECK(ctx.output[0].t.x == doctest::Approx(0.0f)); /* root: masked out -> base */
  CHECK(ctx.output[1].t.x == doctest::Approx(5.0f)); /* child: in mask -> overlay */
}

TEST_CASE("AnimGraph: Additive node adds a fraction of the delta") {
  anim::AnimGraphAsset a;
  a.variables.push_back({"alpha", anim::VarType::Float, glm::vec4(0.5f)});
  a.nodes.resize(4);
  a.nodes[0].kind = anim::NodeKind::ClipSampler;
  a.nodes[0].clip = "Base"; /* x=1 */
  a.nodes[1].kind = anim::NodeKind::ClipSampler;
  a.nodes[1].clip = "Add"; /* x=3 (vs bind 0) */
  a.nodes[2].kind = anim::NodeKind::Additive;
  a.nodes[2].inputs = {0, 1};
  a.nodes[2].weight_var = "alpha";
  a.nodes[3].kind = anim::NodeKind::Result;
  a.nodes[3].inputs = {2};
  a.result_node = 3;

  auto compiled = anim::Compile(a);
  REQUIRE(compiled.has_value());
  anim::AnimGraphDef def = std::move(*compiled);
  anim::AnimGraphContext ctx;
  ctx.Init(def);
  const auto skel = TwoJoint();
  const std::vector<assets::AnimationClip> clips = {BothAt("Base", 1.0f), BothAt("Add", 3.0f)};

  anim::Evaluate(def, ctx, skel, clips, 0.0f);
  CHECK(ctx.output[0].t.x == doctest::Approx(2.5f)); /* 1 + 3*0.5 */
}

TEST_CASE("IK: two-bone solve reaches a reachable target") {
  /* root(0)->mid(1)->end(2), each bone length 1 along +Z (reach 2). */
  assets::SkeletonAsset skel;
  skel.joint_names = {"hip", "knee", "foot"};
  skel.parent_indices = {-1, 0, 1};
  skel.local_bind_poses = {glm::mat4(1.0f), glm::translate(glm::mat4(1.0f), glm::vec3(0, 0, 1)),
                           glm::translate(glm::mat4(1.0f), glm::vec3(0, 0, 1))};
  skel.inverse_bind_matrices = {glm::mat4(1.0f), glm::mat4(1.0f), glm::mat4(1.0f)};
  skel.global_inverse = glm::mat4(1.0f);

  anim::Pose pose;
  anim::FillBindPose(skel, pose);

  const glm::vec3 target(1.0f, 0.0f, 1.0f); /* dist √2 < 2 -> reachable */
  anim::SolveTwoBoneIK(skel, pose, 0, 1, 2, target, glm::vec3(0.0f), 1.0f);

  const glm::vec3 foot = WorldPos(skel, pose, 2);
  CHECK(foot.x == doctest::Approx(target.x).epsilon(0.02));
  CHECK(foot.y == doctest::Approx(target.y).epsilon(0.02));
  CHECK(foot.z == doctest::Approx(target.z).epsilon(0.02));
}

TEST_CASE("IK: LookAt aims the joint's forward axis at the target") {
  assets::SkeletonAsset skel;
  skel.joint_names = {"head"};
  skel.parent_indices = {-1};
  skel.local_bind_poses = {glm::mat4(1.0f)};
  skel.inverse_bind_matrices = {glm::mat4(1.0f)};
  skel.global_inverse = glm::mat4(1.0f);

  anim::Pose pose;
  anim::FillBindPose(skel, pose);
  anim::SolveLookAt(skel, pose, 0, glm::vec3(1, 0, 0), glm::vec3(0, 0, 1), 1.0f);

  const glm::vec3 fwd = pose[0].r * glm::vec3(0, 0, 1);
  CHECK(fwd.x == doctest::Approx(1.0f).epsilon(0.02));
  CHECK(fwd.z == doctest::Approx(0.0f).epsilon(0.02));
}

TEST_CASE("FootIK: foot locks when near ground") {
  /* Build a simple 3-joint leg chain: hip(0)->knee(1)->foot(2) */
  assets::SkeletonAsset skel;
  skel.joint_names = {"hip", "knee", "foot"};
  skel.parent_indices = {-1, 0, 1};
  skel.local_bind_poses.resize(3);
  skel.local_bind_poses[0] = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 1.0f, 0.0f));
  skel.local_bind_poses[1] = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, -0.5f, 0.0f));
  skel.local_bind_poses[2] = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, -0.5f, 0.0f));
  for (u32 j = 0; j < 3; ++j)
    skel.inverse_bind_matrices.push_back(glm::mat4(1.0f));
  skel.global_inverse = glm::mat4(1.0f);

  anim::Pose pose;
  anim::FillBindPose(skel, pose);
  anim::FootIKRunState state;

  /* Foot at Y=0; ground at Y=0; lock_distance=0.3 -> should lock. */
  anim::SolveFootIK(skel, pose, 0, 1, 2, U32_MAX, U32_MAX, U32_MAX, glm::vec3(0.0f, 0.0f, 0.0f),
                    glm::vec3(0.0f), glm::vec3(0.0f), 1.0f, 0.0f, 0.0f, 0.3f, 8.0f, state, 0.016f);
  CHECK(state.left.locked == true);

  /* Give a far target to trigger drift-based unlock over many frames. */
  const glm::vec3 far(1.5f, 0.0f, 0.0f);
  for (int i = 0; i < 30; ++i)
    anim::SolveFootIK(skel, pose, 0, 1, 2, U32_MAX, U32_MAX, U32_MAX, far, glm::vec3(0.0f),
                      glm::vec3(0.0f), 1.0f, 0.0f, 0.0f, 0.3f, 8.0f, state, 0.016f);
  CHECK(state.left.locked == false);
}

TEST_CASE("Pose: MakeAdditive + ApplyAdditive round-trips non-commuting rotations") {
  anim::Pose pose, ref, delta, out;
  pose.joints = {{glm::vec3(0), glm::angleAxis(0.9f, glm::vec3(0, 1, 0)), glm::vec3(1)}};
  ref.joints = {{glm::vec3(0), glm::angleAxis(1.2f, glm::vec3(1, 0, 0)), glm::vec3(1)}};
  anim::MakeAdditive(delta, pose, ref);
  anim::ApplyAdditive(out, ref, delta, 1.0f, nullptr);
  CHECK(std::abs(glm::dot(out[0].r, pose[0].r)) == doctest::Approx(1.0f).epsilon(1e-4));
}
