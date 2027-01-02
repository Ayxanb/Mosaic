#include <doctest.h>

#include <mosaic/animation/anim_graph.hpp>
#include <mosaic/animation/animation_system.hpp>
#include <mosaic/animation/components.hpp>
#include <mosaic/animation/root_motion.hpp>
#include <mosaic/ecs/world.hpp>

#include <glm/gtc/quaternion.hpp>
#include <glm/gtx/quaternion.hpp>

/* Root-motion extraction: translation/rotation deltas read from the clip
   between two times, including the loop-wrap split. The ECS application of the
   delta is covered later in the animation system; here we verify the math only.
 */

using namespace mosaic;
namespace anim = mosaic::animation;

namespace {

assets::SkeletonAsset OneJoint() {
  assets::SkeletonAsset s;
  s.joint_names = {"root"};
  s.parent_indices = {-1};
  s.local_bind_poses = {glm::mat4(1.0f)};
  s.inverse_bind_matrices = {glm::mat4(1.0f)};
  s.global_inverse = glm::mat4(1.0f);
  return s;
}

/* Root translates 0 -> +10 X over 1s. */
assets::AnimationClip MovingClip() {
  assets::AnimationClip c;
  c.name = "Move";
  c.duration = 1.0f;
  assets::JointTrack t;
  t.joint_index = 0;
  t.pos_times = {0.0f, 1.0f};
  t.positions = {{0, 0, 0}, {10, 0, 0}};
  c.tracks.push_back(std::move(t));
  return c;
}

} /* namespace */

TEST_CASE("RootMotion: FindRootJoint returns the parentless joint") {
  CHECK(anim::FindRootJoint(OneJoint()) == 0u);
}

TEST_CASE("RootMotion: forward segment delta is the in-clip translation") {
  const auto skel = OneJoint();
  const auto clip = MovingClip();
  const anim::RootMotionDelta d = anim::ExtractRootMotion(skel, clip, 0, 0.0f, 0.5f);
  CHECK(d.translation.x == doctest::Approx(5.0f));
  CHECK(d.translation.y == doctest::Approx(0.0f));
}

TEST_CASE("RootMotion: wrapped delta sums across the loop boundary") {
  const auto skel = OneJoint();
  const auto clip = MovingClip();
  /* 0.8 -> end (+2) then start -> 0.2 (+2) = +4 */
  const anim::RootMotionDelta d = anim::ExtractRootMotion(skel, clip, 0, 0.8f, 0.2f);
  CHECK(d.translation.x == doctest::Approx(4.0f));
}

TEST_CASE("RootMotion: a root_motion-flagged source feeds the context and "
          "strips the pose") {
  anim::AnimGraphAsset a;
  a.nodes.resize(2);
  a.nodes[0].kind = anim::NodeKind::ClipSampler;
  a.nodes[0].clip = "Move";
  a.nodes[0].root_motion = true;
  a.nodes[1].kind = anim::NodeKind::Result;
  a.nodes[1].inputs = {0};
  a.result_node = 1;

  auto compiled = anim::Compile(a);
  REQUIRE(compiled.has_value());
  anim::AnimGraphDef def = std::move(*compiled);
  anim::AnimGraphContext ctx;
  ctx.Init(def);
  const auto skel = OneJoint();
  const std::vector<assets::AnimationClip> clips = {MovingClip()};

  anim::Evaluate(def, ctx, skel, clips, 0.1f); /* normalized time 0 -> 0.1 -> +1 X over the step */
  CHECK(ctx.root_motion_set);
  CHECK(ctx.root_translation.x == doctest::Approx(1.0f).epsilon(0.01));
  CHECK(ctx.output[0].t.x == doctest::Approx(0.0f)); /* root stripped in-place (bind X) */
}

TEST_CASE("RootMotion: rotation delta is the in-clip yaw change") {
  auto skel = OneJoint();
  assets::AnimationClip clip;
  clip.name = "Turn";
  clip.duration = 1.0f;
  assets::JointTrack t;
  t.joint_index = 0;
  t.rot_times = {0.0f, 1.0f};
  t.rotations = {glm::quat(1, 0, 0, 0), glm::angleAxis(glm::radians(90.0f), glm::vec3(0, 1, 0))};
  clip.tracks.push_back(std::move(t));

  const anim::RootMotionDelta d = anim::ExtractRootMotion(skel, clip, 0, 0.0f, 1.0f);
  const glm::vec3 v = d.rotation * glm::vec3(1, 0, 0); /* +X rotated 90° about Y -> -Z */
  CHECK(v.z == doctest::Approx(-1.0f).epsilon(0.001));
}

TEST_CASE("RootMotion: the direct player moves on across loops and changes of clip") {
  /* A stride of 0.8 m, which a guess from two poses takes for a step back when it loops. */
  const auto stride = [](f32 from, f32 to) {
    assets::AnimationClip clip = MovingClip();
    clip.tracks[0].positions = {{from, 0, 0}, {to, 0, 0}};
    return clip;
  };
  ecs::World world;
  const ecs::Entity entity = world.Create();
  world.Add<ecs::SkeletonComponent>(entity).skeleton = OneJoint();
  auto &player = world.Add<ecs::AnimatorComponent>(entity);
  player.clips = {stride(0.0f, 0.8f), stride(-0.5f, 0.3f)};
  player.apply_root_motion = true;

  for (const f32 speed : {1.0f, -1.0f}) {
    player.speed = speed;
    for (int i = 0; i < 9; ++i) {
      anim::UpdateAnimation(world, 0.3f);
      CHECK(player.root_motion_delta.x == doctest::Approx(0.24f * speed).epsilon(0.01));
    }
  }

  player.speed = 1.0f;
  player.current_clip = 1u;
  anim::UpdateAnimation(world, 0.1f);
  CHECK(player.root_motion_delta.x == doctest::Approx(0.08f).epsilon(0.01));

  player.playing = false;
  anim::UpdateAnimation(world, 0.1f);
  CHECK(player.root_motion_delta.x == doctest::Approx(0.0f));
}
