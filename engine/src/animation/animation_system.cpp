#include <mosaic/animation/animation_system.hpp>

#include <mosaic/animation/anim_graph.hpp>
#include <mosaic/animation/clip_sampling.hpp>
#include <mosaic/animation/components.hpp>
#include <mosaic/animation/foot_placement.hpp>
#include <mosaic/animation/montage.hpp>
#include <mosaic/animation/root_motion.hpp>
#include <mosaic/animation/skinning.hpp>
#include <mosaic/assets/assets.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/math/math.hpp>

#include <algorithm>
#include <cmath>
#include <memory>

#include "animation_log.hpp"

namespace mosaic::animation {

namespace {

/* Direct player: one clip, no blending. Transitions belong to the graph. */
void DirectPlay(ecs::AnimatorComponent &anim, const assets::SkeletonAsset &skel, f32 dt,
                Pose &out) {
  if (anim.current_clip >= anim.clips.size()) {
    FillBindPose(skel, out);
    return;
  }
  const assets::AnimationClip &clip = anim.clips[anim.current_clip];
  if (anim.playing)
    anim.time = AdvanceClipTime(anim.time, dt * anim.speed, clip, anim.looping);
  SampleClip(skel, clip, anim.time, out);
}

/* Compute the root-motion delta for this entity and strip the animated root
   joint from the pose (the strip prevents the mesh root from double-moving).
   Writes only AnimatorComponent fields and the pose - never the Transform, so
   the animator's system declaration stays cycle-free. The accurate delta comes
   from the graph (a root_motion-flagged source already extracted it loop-aware
   and stripped the pose); otherwise it is estimated frame-to-frame from the
   root joint (XZ + yaw) and stripped here. Applying the delta to the Transform
   is RootMotionSystem's job (PostUpdate stage). */
void ComputeRootMotion(ecs::AnimatorComponent &anim, const assets::SkeletonAsset &skel, Pose &pose,
                       bool from_graph, glm::vec3 graph_t, glm::quat graph_r) {
  const u32 root = FindRootJoint(skel);
  if (root == U32_MAX || root >= pose.Size()) {
    anim.root_motion_delta = glm::vec3(0.0f);
    anim.root_motion_rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
    return;
  }

  glm::vec3 d(0.0f);
  glm::quat dq(1.0f, 0.0f, 0.0f, 0.0f);
  if (from_graph) {
    d = graph_t;
    dq = glm::normalize(graph_r);
    if (dq.w < 0.0f)
      dq = -dq;
    anim.prev_root_pos = pose[root].t; /* pose already stripped at the source */
    anim.prev_root_rot = pose[root].r;
    anim.has_prev_root = true;
  } else {
    const glm::vec3 cur = pose[root].t;
    const glm::quat cur_rot = pose[root].r;
    if (anim.has_prev_root) {
      const glm::vec3 raw = cur - anim.prev_root_pos;
      if (std::fabs(raw.x) < 1.0f && std::fabs(raw.z) < 1.0f)
        d = glm::vec3(raw.x, 0.0f, raw.z);
      dq = glm::normalize(cur_rot * glm::inverse(anim.prev_root_rot));
      if (dq.w < 0)
        dq = -dq;
      if (std::fabs(2.0f * std::atan2(dq.y, dq.w)) > 1.0f) {
        dq = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
      } /* wrap */
    }
    anim.prev_root_pos = cur;
    anim.prev_root_rot = cur_rot;
    anim.has_prev_root = true;
  }
  anim.root_motion_delta = d;
  anim.root_motion_rotation = dq;

  /* Strip the animated root joint back to bind so the mesh root does not
     double-move - only when the motion is actually applied to the transform,
     mirroring the old inline apply step. The graph path is stripped at source.
   */
  if (!from_graph && (anim.apply_root_motion || anim.apply_root_rotation)) {
    if (anim.apply_root_motion) {
      const glm::vec3 bind = skel.local_bind_poses.size() > root
                                 ? glm::vec3(skel.local_bind_poses[root][3])
                                 : glm::vec3(0.0f);
      pose[root].t = glm::vec3(bind.x, pose[root].t.y, bind.z);
    }
    if (anim.apply_root_rotation) {
      pose[root].r = skel.local_bind_poses.size() > root
                         ? mosaic::math::RotationFromMat3(glm::mat3(skel.local_bind_poses[root]))
                         : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
    }
  }
}

/* Lazily load + compile the .animgraph referenced by the component. A failure
   leaves the entity in bind pose, so it is logged and kept on the component for
   the inspector. */
void EnsureGraphLoaded(ecs::AnimationGraphComponent &gc, const Assets *assets) {
  gc.loaded = true;
  gc.def.reset();
  gc.load_error.clear();
  if (!gc.graph_path.IsValid())
    return;
  if (assets == nullptr) {
    gc.load_error = "no Assets service available to read the graph";
    MOSAIC_LOG_WARN(logcat::LogAnim,
                    "Loading animation graph '{}' failed: {}; entity stays in bind pose",
                    gc.graph_path.Path(), gc.load_error);
    return;
  }
  auto loaded = LoadGraph(*assets, gc.graph_path.Path());
  if (!loaded) {
    gc.load_error = loaded.error().message;
    MOSAIC_LOG_WARN(logcat::LogAnim,
                    "Loading animation graph failed: {}; entity stays in bind pose", gc.load_error);
    return;
  }
  auto compiled = Compile(*loaded);
  if (!compiled) {
    gc.load_error = compiled.error().message;
    MOSAIC_LOG_WARN(logcat::LogAnim,
                    "Compiling animation graph '{}' failed: {}; entity stays in bind pose",
                    gc.graph_path.Path(), gc.load_error);
    return;
  }
  gc.def = std::make_shared<const AnimGraphDef>(std::move(*compiled));
}

} /* namespace */

void UpdateAnimation(ecs::World &world, f32 dt, const Assets *assets, const GroundQuery *ground) {
  /* Reused across entities so the direct-player path allocates its pose buffer
     at most once per frame (the graph path poses into its own persistent
     ctx.output). */
  Pose scratch;
  IkWorkspace ik_scratch;

  for (auto [e, anim, sk] : world.View<ecs::AnimatorComponent, ecs::SkeletonComponent>()) {
    if (sk.skeleton.JointCount() == 0)
      continue;

    /* Motion vectors: last frame's palette becomes prev. Swap (not copy) -
       current is fully rewritten by BuildSkinningPalette below. */
    std::swap(sk.prev_palette, sk.current_palette);

    Pose *pose = &scratch;
    bool graph_rm = false;
    glm::vec3 graph_t(0.0f);
    glm::quat graph_r(1.0f, 0.0f, 0.0f, 0.0f);
    glm::mat4 mesh_to_world = sk.mesh_to_entity;
    const auto *wt = world.TryGetConst<ecs::WorldTransformComponent>(e);
    if (wt)
      mesh_to_world = wt->world * mesh_to_world;

    auto *gc = world.TryGet<ecs::AnimationGraphComponent>(e);
    if (gc)
      gc->context.notifies.clear();
    if (gc && !gc->paused) {
      if (!gc->loaded)
        EnsureGraphLoaded(*gc, assets);
      if (gc->def) {
        if (wt) /* without one, the game places the character itself */
          gc->context.character_world = mesh_to_world * sk.skeleton.global_inverse;
        Evaluate(*gc->def, gc->context, sk.skeleton, anim.clips, anim.playing ? dt : 0.0f);
        pose = &gc->context.output; /* the graph path never strips the pose here */
        graph_rm = gc->context.root_motion_set;
        graph_t = gc->context.root_translation;
        graph_r = gc->context.root_rotation;
      } else {
        FillBindPose(sk.skeleton, scratch);
      }
    } else {
      DirectPlay(anim, sk.skeleton, dt, scratch);
    }

    /* Compute the delta + strip the pose root; applying it to the Transform
       happens in RootMotionSystem (PostUpdate) so the read of world
       orientation is declared and acyclic. */
    ComputeRootMotion(anim, sk.skeleton, *pose, graph_rm, graph_t, graph_r);

    /* Montage / slot overlays: tick + blend on top of the graph output. */
    if (gc) {
      TickMontages(gc->context, anim.playing ? dt : 0.0f, anim.clips);
      ApplyMontages(gc->context, sk.skeleton, anim.clips, *pose);
    }

    if (ground != nullptr) {
      if (auto *placement = world.TryGet<ecs::FootPlacementComponent>(e))
        SolveFootPlacement(sk.skeleton, *pose, mesh_to_world, *ground, world, e, *placement,
                           anim.playing ? dt : 0.0f, &ik_scratch);
    }

    BuildSkinningPalette(sk.skeleton, *pose, sk.current_palette);
  }
}

} /* namespace mosaic::animation */

namespace mosaic::animation {

ecs::SystemDescription AnimatorSystem::Describe() const {
  return ecs::SystemDescription{
      .name = "mosaic.animation.animator",
      .phase = ecs::SystemPhase::Update,
      .reads = {ecs::ComponentIdFor<ecs::AnimatorComponent>(),
                ecs::ComponentIdFor<ecs::SkeletonComponent>(),
                ecs::ComponentIdFor<ecs::AnimationGraphComponent>(),
                ecs::ComponentIdFor<ecs::FootPlacementComponent>(),
                ecs::ComponentIdFor<ecs::WorldTransformComponent>()},
      .writes = {ecs::ComponentIdFor<ecs::AnimatorComponent>(),
                 ecs::ComponentIdFor<ecs::SkeletonComponent>(),
                 ecs::ComponentIdFor<ecs::AnimationGraphComponent>(),
                 ecs::ComponentIdFor<ecs::FootPlacementComponent>()},
      .read_resources = ecs::ResourceIds<Assets, GroundQuery>(),
  };
}

void AnimatorSystem::Execute(ecs::SystemContext &ctx) {
  auto &world = *ctx.world;
  animation::UpdateAnimation(world, ctx.dt, ctx.resources.TryGet<const Assets>(),
                             ctx.resources.TryGet<const GroundQuery>());
}

/* Applies the root-motion delta AnimatorSystem accumulated into each
   AnimatorComponent, in PostUpdate - after Update's TransformSystem propagated
   this frame's world transforms, so the conversion reads a fresh world
   orientation. A separate execution stage from TransformSystem by design: both
   touch TransformComponent/WorldTransformComponent in opposite directions,
   which a same-stage declaration would turn into a genuine data cycle. */
ecs::SystemDescription RootMotionSystem::Describe() const {
  return ecs::SystemDescription{
      .name = "mosaic.animation.root_motion",
      .phase = ecs::SystemPhase::PostUpdate,
      .reads = {ecs::ComponentIdFor<ecs::AnimatorComponent>(),
                ecs::ComponentIdFor<ecs::TransformComponent>(),
                ecs::ComponentIdFor<ecs::WorldTransformComponent>()},
      .writes = {ecs::ComponentIdFor<ecs::AnimatorComponent>(),
                 ecs::ComponentIdFor<ecs::TransformComponent>()},
  };
}

void RootMotionSystem::Execute(ecs::SystemContext &ctx) {
  auto &world = *ctx.world;
  for (auto [e, anim, tr] : world.View<ecs::AnimatorComponent, ecs::TransformComponent>()) {
    if (!anim.apply_root_motion && !anim.apply_root_rotation) {
      anim.root_motion_velocity = glm::vec3(0.0f);
      continue;
    }
    glm::quat world_rot = tr.rotation;
    if (auto *wt = world.TryGet<ecs::WorldTransformComponent>(e))
      world_rot = mosaic::math::RotationFromMat3(glm::mat3(wt->world));
    const glm::vec3 world_delta =
        anim.apply_root_motion ? (world_rot * anim.root_motion_delta) : glm::vec3(0.0f);
    anim.root_motion_velocity = (ctx.dt > 0.0f) ? (world_delta / ctx.dt) : glm::vec3(0.0f);
    if (!anim.apply_to_transform)
      continue;
    if (anim.apply_root_motion)
      tr.position += world_delta;
    if (anim.apply_root_rotation) {
      glm::quat dq = anim.root_motion_rotation;
      if (dq.w < 0.0f)
        dq = -dq;
      const f32 yaw = 2.0f * std::atan2(dq.y, dq.w);
      tr.rotation = glm::normalize(glm::angleAxis(yaw, glm::vec3(0, 1, 0)) * tr.rotation);
    }
  }
}

} /* namespace mosaic::animation */
