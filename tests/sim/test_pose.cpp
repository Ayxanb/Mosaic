#include <doctest.h>

#include <mosaic/animation/clip_sampling.hpp>
#include <mosaic/animation/pose.hpp>
#include <mosaic/animation/skinning.hpp>
#include <mosaic/assets/skeleton.hpp>

#include <glm/gtc/quaternion.hpp>
#include <glm/gtx/quaternion.hpp>

/* GPU-free coverage for the engine/animation pose layer: pose compose/blend,
   the N-way weighted accumulator (nlerp-of-many), clip sampling + cursor
   advance, and the local-pose -> skinning-palette hierarchy math. The GPU upload
   (UploadSkinningPalette) is not covered here. */

using namespace mosaic;
namespace anim = mosaic::animation;

namespace {

anim::JointTransform JT(glm::vec3 t, glm::quat r = glm::quat(1, 0, 0, 0),
                        glm::vec3 s = glm::vec3(1)) {
  return anim::JointTransform{t, r, s};
}

/* Identity single-joint skeleton (identity bind / inverse-bind /
 * global-inverse). */
assets::SkeletonAsset OneJoint() {
  assets::SkeletonAsset s;
  s.joint_names = {"root"};
  s.parent_indices = {-1};
  s.local_bind_poses = {glm::mat4(1.0f)};
  s.inverse_bind_matrices = {glm::mat4(1.0f)};
  s.global_inverse = glm::mat4(1.0f);
  return s;
}

} /* namespace */

TEST_CASE("Pose: Compose places translation and scales rotation columns") {
  const glm::mat4 m = anim::Compose(JT({1, 2, 3}, glm::quat(1, 0, 0, 0), {2, 3, 4}));
  CHECK(m[3].x == doctest::Approx(1.0f));
  CHECK(m[3].y == doctest::Approx(2.0f));
  CHECK(m[3].z == doctest::Approx(3.0f));
  CHECK(m[0][0] == doctest::Approx(2.0f));
  CHECK(m[1][1] == doctest::Approx(3.0f));
  CHECK(m[2][2] == doctest::Approx(4.0f));
}

TEST_CASE("Pose: 2-way Blend mixes translation and slerps rotation") {
  anim::Pose a, b;
  a.joints = {JT({0, 0, 0})};
  b.joints = {JT({10, 0, 0}, glm::angleAxis(glm::radians(90.0f), glm::vec3(0, 1, 0)))};

  anim::Pose out;
  anim::Blend(out, a, b, 0.0f);
  CHECK(out[0].t.x == doctest::Approx(0.0f));

  anim::Blend(out, a, b, 1.0f);
  CHECK(out[0].t.x == doctest::Approx(10.0f));

  anim::Blend(out, a, b, 0.5f);
  CHECK(out[0].t.x == doctest::Approx(5.0f));
  /* Halfway slerp of a 90° yaw rotates +X toward -Z by 45°. */
  const glm::vec3 v = out[0].r * glm::vec3(1, 0, 0);
  CHECK(v.x == doctest::Approx(std::cos(glm::radians(45.0f))).epsilon(0.001));
  CHECK(v.z == doctest::Approx(-std::sin(glm::radians(45.0f))).epsilon(0.001));
}

TEST_CASE("Pose: PoseAccumulator averages equal-weight contributors") {
  anim::Pose p0, p1;
  p0.joints = {JT({0, 0, 0})};
  p1.joints = {JT({4, 0, 0})};

  anim::PoseAccumulator acc;
  acc.Reset(1);
  acc.Add(p0, 1.0f);
  acc.Add(p1, 3.0f); /* weighted mean -> 0*0.25 + 4*0.75 = 3 */

  anim::Pose out;
  acc.Finalize(out);
  CHECK(acc.Total() == doctest::Approx(4.0f));
  CHECK(out[0].t.x == doctest::Approx(3.0f));
}

TEST_CASE("Pose: PoseAccumulator with ~0 total leaves the fallback pose untouched") {
  anim::PoseAccumulator acc;
  acc.Reset(1);

  anim::Pose out;
  out.joints = {JT({7, 8, 9})}; /* pre-filled bind/fallback */
  acc.Finalize(out);
  CHECK(out[0].t.x == doctest::Approx(7.0f));
  CHECK(out[0].t.y == doctest::Approx(8.0f));
}

TEST_CASE("ClipSampling: SampleClip interpolates a position track") {
  assets::SkeletonAsset skel = OneJoint();
  assets::AnimationClip clip;
  clip.name = "Slide";
  clip.duration = 1.0f;
  assets::JointTrack track;
  track.joint_index = 0;
  track.pos_times = {0.0f, 1.0f};
  track.positions = {{0, 0, 0}, {10, 0, 0}};
  clip.tracks.push_back(std::move(track));

  anim::Pose pose;
  anim::SampleClip(skel, clip, 0.0f, pose);
  CHECK(pose[0].t.x == doctest::Approx(0.0f));
  anim::SampleClip(skel, clip, 0.5f, pose);
  CHECK(pose[0].t.x == doctest::Approx(5.0f));
  anim::SampleClip(skel, clip, 1.0f, pose);
  CHECK(pose[0].t.x == doctest::Approx(10.0f));
  /* Untracked streams fall back to bind: identity rotation, unit scale. */
  CHECK(pose[0].s.x == doctest::Approx(1.0f));
}

TEST_CASE("ClipSampling: AdvanceClipTime loops vs clamps") {
  assets::AnimationClip clip;
  clip.duration = 1.0f;
  CHECK(anim::AdvanceClipTime(0.8f, 0.4f, clip, /*loop=*/true) == doctest::Approx(0.2f));
  CHECK(anim::AdvanceClipTime(0.8f, 0.4f, clip, /*loop=*/false) == doctest::Approx(1.0f));
}

TEST_CASE("Skinning: BuildSkinningPalette resolves identity rig to the pose "
          "transform") {
  assets::SkeletonAsset skel = OneJoint();
  anim::Pose pose;
  pose.joints = {JT({1, 0, 0})};

  std::vector<glm::mat4> palette;
  anim::BuildSkinningPalette(skel, pose, palette);
  REQUIRE(palette.size() == 1u);
  CHECK(palette[0][3].x == doctest::Approx(1.0f));
}

TEST_CASE("Skinning: BuildSkinningPalette accumulates parent -> child world "
          "transforms") {
  assets::SkeletonAsset skel;
  skel.joint_names = {"root", "child"};
  skel.parent_indices = {-1, 0};
  skel.local_bind_poses = {glm::mat4(1.0f), glm::mat4(1.0f)};
  skel.inverse_bind_matrices = {glm::mat4(1.0f), glm::mat4(1.0f)};
  skel.global_inverse = glm::mat4(1.0f);

  anim::Pose pose;
  pose.joints = {JT({1, 0, 0}), JT({0, 1, 0})};

  std::vector<glm::mat4> palette;
  anim::BuildSkinningPalette(skel, pose, palette);
  REQUIRE(palette.size() == 2u);
  /* child world = T(1,0,0) * T(0,1,0) = T(1,1,0). */
  CHECK(palette[1][3].x == doctest::Approx(1.0f));
  CHECK(palette[1][3].y == doctest::Approx(1.0f));
}
