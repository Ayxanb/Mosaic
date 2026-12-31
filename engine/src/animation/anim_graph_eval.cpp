#include <mosaic/animation/anim_graph.hpp>

#include <mosaic/animation/clip_sampling.hpp>
#include <mosaic/animation/ik.hpp>
#include <mosaic/animation/root_motion.hpp>
#include <mosaic/math/math.hpp>

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <memory_resource>

namespace mosaic::animation {

namespace {

/* The count comes from a file, and an unreachable target uses all of them every frame. */
constexpr u32 kMaxFabrikIterations = 256u;

/* Advance a normalized phase by `adv`, wrapping into [0,1) when looping or
 * clamping. */
f32 AdvancePhase(f32 phase, f32 adv, bool loop) {
  phase += adv;
  if (loop) {
    phase = std::fmod(phase, 1.0f);
    if (phase < 0.0f)
      phase += 1.0f;
    return phase;
  }
  return std::clamp(phase, 0.0f, 1.0f);
}

i32 ClipIndex(const base::StringMap<i32> &clip_map, std::string_view name) {
  const auto it = clip_map.find(name);
  return it == clip_map.end() ? -1 : it->second;
}

/* Zero the root joint's in-place locomotion after its motion has been lifted
   into the context: freeze XZ to the bind position (keep the animated Y so hops
   still read), reset rotation to bind. Shared by the single-clip and
   blend-space root-motion paths. */
void StripRootMotion(const assets::SkeletonAsset &skel, u32 root, Pose &out) {
  if (root >= out.Size())
    return;
  const bool have_bind = skel.local_bind_poses.size() > root;
  const glm::vec3 bind = have_bind ? glm::vec3(skel.local_bind_poses[root][3]) : glm::vec3(0.0f);
  out[root].t = glm::vec3(bind.x, out[root].t.y, bind.z);
  out[root].r = have_bind ? mosaic::math::RotationFromMat3(glm::mat3(skel.local_bind_poses[root]))
                          : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
}

/* Extract the root joint's motion from `clip` over the phase step (loop-aware)
   into the context delta, and strip the in-place root motion (XZ + rotation ->
   bind) from `out`. */
void ApplyRootMotionSource(const assets::SkeletonAsset &skel, const assets::AnimationClip &clip,
                           f32 prev_phase, f32 new_phase, AnimGraphContext &ctx, Pose &out) {
  const u32 root = FindRootJoint(skel);
  if (root == U32_MAX)
    return;
  const f32 dur = clip.duration;
  const RootMotionDelta d = ExtractRootMotion(skel, clip, root, prev_phase * dur, new_phase * dur);
  ctx.root_translation = d.translation;
  ctx.root_rotation = d.rotation;
  ctx.root_motion_set = true;
  StripRootMotion(skel, root, out);
}

/* Fire every clip event whose normalized time falls in (prev_phase, phase] for forward steps
   or [phase, prev_phase) for reverse steps, handling wrap-around without flooding. */
void DetectEvents(const assets::AnimationClip &clip, f32 prev_phase, f32 phase, f32 delta,
                  AnimGraphContext &ctx) {
  if (clip.events.empty() || delta == 0.0f)
    return;
  const bool forward = delta > 0.0f;
  const bool wrapped = forward ? (phase < prev_phase) : (phase > prev_phase);
  for (const assets::AnimationEvent &ev : clip.events) {
    const f32 ev_phase = clip.duration > 1e-6f ? ev.time / clip.duration : 0.0f;
    bool fired = false;
    if (forward) {
      if (wrapped)
        fired = (ev_phase > prev_phase || ev_phase <= phase);
      else
        fired = (ev_phase > prev_phase && ev_phase <= phase) ||
                (prev_phase == 0.0f && ev_phase == 0.0f && phase > 0.0f);
    } else {
      if (wrapped)
        fired = (ev_phase < prev_phase || ev_phase >= phase);
      else
        fired = (ev_phase < prev_phase && ev_phase >= phase);
    }
    if (fired)
      ctx.FireNotify({ev.name, ev.payload, clip.name, {}, ev.time});
  }
}

void EvalSource(const GraphNode &node, NodeState &st, const assets::SkeletonAsset &skel,
                const std::vector<assets::AnimationClip> &clips,
                const base::StringMap<i32> &clip_map, AnimGraphContext &ctx, f32 dt, Pose &out) {
  const f32 rate = node.rate_var.empty() ? 1.0f : ctx.GetFloat(node.rate_var);
  const f32 eff = node.speed * rate;
  f32 prev_phase = node.sync_group.empty() ? st.phase : ctx.sync_phase[node.sync_group];
  f32 step_delta = 0.0f;

  /* Advance the playback phase and return the value to sample at. For a sync
     group the phase is shared and advanced once per frame (by the first member
     to evaluate); the rest sample at the same phase so their feet stay aligned
     across walk<->run blends. */
  const auto advance = [&](f32 adv) -> f32 {
    step_delta = adv;
    if (node.sync_group.empty()) {
      st.phase = AdvancePhase(st.phase, adv, node.loop);
      return st.phase;
    }
    f32 &gp = ctx.sync_phase[node.sync_group];
    u8 &ticked = ctx.sync_ticked[node.sync_group];
    if (!ticked) {
      ctx.sync_prev_phase[node.sync_group] = gp;
      gp = AdvancePhase(gp, adv, node.loop);
      ticked = 1;
    }
    prev_phase = ctx.sync_prev_phase[node.sync_group];
    return gp;
  };

  if (node.kind == NodeKind::ClipSampler) {
    const i32 ci = ClipIndex(clip_map, node.clip);
    if (ci < 0) {
      /* Clip not imported (its FBX hasn't been dropped in yet). We still show
         the bind pose, but we must still advance phase at a nominal 1s
         cadence -- otherwise st.phase (or the sync group's phase) is frozen
         at 0 forever, and any transition gated on this state's exit_time
         (t.exit_time > 0, checked against `phase` in UpdateSMControl) can
         never fire. That turns "missing clip" into a permanent state-machine
         trap instead of the documented "bind pose, still functional"
         fallback. */
      advance(dt * eff);
      FillBindPose(skel, out);
      return;
    }
    const assets::AnimationClip &clip = clips[static_cast<u32>(ci)];
    const f32 dur = clip.duration;
    const f32 phase = advance(dur > 1e-6f ? dt * eff / dur : 0.0f);
    SampleClip(skel, clip, phase * dur, out);
    DetectEvents(clip, prev_phase, phase, step_delta, ctx);
    if (node.root_motion)
      ApplyRootMotionSource(skel, clip, prev_phase, phase, ctx, out);
    return;
  }

  /* BlendSpace1D / BlendSpace2D: phase-matched blend of N clip samples. */
  const auto &samples_clip = [&](u32 i) -> const std::string & {
    return node.kind == NodeKind::BlendSpace2D ? node.samples_2d[i].clip : node.samples_1d[i].clip;
  };
  const u32 ns = node.kind == NodeKind::BlendSpace2D ? static_cast<u32>(node.samples_2d.size())
                                                     : static_cast<u32>(node.samples_1d.size());
  std::vector<f32> &w = ctx.bs_weights;
  if (node.kind == NodeKind::BlendSpace2D) {
    EvalBlendSpace2D(node.samples_2d, ctx.GetFloat(node.x_var), ctx.GetFloat(node.y_var), w);
  } else {
    EvalBlendSpace1D(node.samples_1d, ctx.GetFloat(node.x_var), w);
  }

  /* Phase advances on the weighted-average clip duration so feet stay in step.
   */
  f32 weighted_dur = 0.0f;
  for (u32 i = 0; i < ns; ++i) {
    if (w[i] <= 1e-4f)
      continue;
    const i32 ci = ClipIndex(clip_map, samples_clip(i));
    if (ci >= 0)
      weighted_dur += w[i] * clips[static_cast<u32>(ci)].duration;
  }
  const f32 phase = advance(weighted_dur > 1e-6f ? dt * eff / weighted_dur : 0.0f);

  FillBindPose(skel, out);
  PoseAccumulator &acc = ctx.bs_accum;
  acc.Reset(skel.JointCount());
  Pose &tmp = ctx.bs_sample;
  for (u32 i = 0; i < ns; ++i) {
    if (w[i] <= 1e-4f)
      continue;
    const i32 ci = ClipIndex(clip_map, samples_clip(i));
    if (ci < 0)
      continue;
    const assets::AnimationClip &clip = clips[static_cast<u32>(ci)];
    SampleClip(skel, clip, phase * clip.duration, tmp);
    acc.Add(tmp, w[i]);
  }
  acc.Finalize(out);

  /* Events follow the dominant (highest-weight) sample's clip so footsteps fire
     once, not once per contributing sample. Root motion, in contrast, is
     blended across all contributors by weight: following only the dominant clip
     snaps the entity's speed as dominance flips at a ~50/50 crossover
     (walk<->run), which reads as a hitch. Translation is a weighted sum; rotation
     a weighted nlerp (hemisphere-aligned accumulate, then normalize). Weights
     sum to 1. */
  if (node.root_motion) {
    const u32 root = FindRootJoint(skel);
    if (root != U32_MAX) {
      glm::vec3 blend_t(0.0f);
      glm::quat blend_r(0.0f, 0.0f, 0.0f, 0.0f);
      for (u32 i = 0; i < ns; ++i) {
        if (w[i] <= 1e-4f)
          continue;
        const i32 ci = ClipIndex(clip_map, samples_clip(i));
        if (ci < 0)
          continue;
        const assets::AnimationClip &clip = clips[static_cast<u32>(ci)];
        const f32 dur = clip.duration;
        const RootMotionDelta d =
            ExtractRootMotion(skel, clip, root, prev_phase * dur, phase * dur);
        blend_t += w[i] * d.translation;
        const f32 sign = glm::dot(blend_r, d.rotation) < 0.0f ? -1.0f : 1.0f;
        blend_r += (w[i] * sign) * d.rotation;
      }
      ctx.root_translation = blend_t;
      ctx.root_rotation = glm::dot(blend_r, blend_r) > 1e-12f ? glm::normalize(blend_r)
                                                              : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
      ctx.root_motion_set = true;
      StripRootMotion(skel, root, out);
    }
  }

  i32 best = -1;
  f32 best_w = 0.0f;
  for (u32 i = 0; i < ns; ++i)
    if (w[i] > best_w) {
      const i32 ci = ClipIndex(clip_map, samples_clip(i));
      if (ci >= 0) {
        best = ci;
        best_w = w[i];
      }
    }
  if (best >= 0)
    DetectEvents(clips[static_cast<u32>(best)], prev_phase, phase, step_delta, ctx);
}

bool EvalCondition(const Condition &c, const AnimGraphContext &ctx) {
  const i32 vi = ctx.VarIndex(c.var);
  if (c.op == Compare::TriggerSet)
    return vi >= 0 && static_cast<u32>(vi) < ctx.triggers.size() &&
           ctx.triggers[static_cast<u32>(vi)] != 0;
  const f32 v = (vi >= 0 && static_cast<u32>(vi) < ctx.values.size())
                    ? ctx.values[static_cast<u32>(vi)].x
                    : 0.0f;
  switch (c.op) {
  case Compare::IsTrue:
    return v > 0.5f;
  case Compare::IsFalse:
    return v <= 0.5f;
  case Compare::Greater:
    return v > c.value;
  case Compare::Less:
    return v < c.value;
  case Compare::GreaterEqual:
    return v >= c.value;
  case Compare::LessEqual:
    return v <= c.value;
  case Compare::Equal:
    return std::fabs(v - c.value) < 1e-4f;
  case Compare::NotEqual:
    return std::fabs(v - c.value) >= 1e-4f;
  default:
    return false;
  }
}

bool AllConditions(const std::vector<Condition> &cs, const AnimGraphContext &ctx) {
  for (const Condition &c : cs)
    if (!EvalCondition(c, ctx))
      return false;
  return true;
}

void ConsumeTriggers(const std::vector<Condition> &cs, AnimGraphContext &ctx) {
  for (const Condition &c : cs)
    if (c.op == Compare::TriggerSet) {
      const i32 vi = ctx.VarIndex(c.var);
      if (vi >= 0)
        ctx.triggers[static_cast<u32>(vi)] = 0;
    }
}

u32 SmContent(const GraphNode &n, u32 state) {
  return state < n.inputs.size() ? n.inputs[state] : U32_MAX;
}

/* Speculative playback phase for a state's content node this frame, computed
   the same way EvalSource advances it (dt * speed / clip_duration), so
   exit_time gates fire on the frame the pose actually reaches that phase - not
   one frame early/late. Falls back to a nominal 1 s cadence when the content
   isn't a clip with a known duration. */
f32 SpeculativeStatePhase(const GraphNode &content, f32 cur_phase, AnimGraphContext &ctx,
                          const std::vector<assets::AnimationClip> &clips,
                          const base::StringMap<i32> &clip_map, f32 dt) {
  const f32 rate = content.rate_var.empty() ? 1.0f : ctx.GetFloat(content.rate_var);
  const f32 eff = content.speed * rate;
  f32 dur = 1.0f;
  if (content.kind == NodeKind::ClipSampler) {
    const i32 ci = ClipIndex(clip_map, content.clip);
    if (ci >= 0)
      dur = clips[static_cast<u32>(ci)].duration;
  } else if (content.kind == NodeKind::BlendSpace1D || content.kind == NodeKind::BlendSpace2D) {
    const bool is_2d = content.kind == NodeKind::BlendSpace2D;
    const u32 ns = is_2d ? static_cast<u32>(content.samples_2d.size())
                         : static_cast<u32>(content.samples_1d.size());
    std::vector<f32> &w = ctx.bs_weights;
    if (is_2d) {
      EvalBlendSpace2D(content.samples_2d, ctx.GetFloat(content.x_var), ctx.GetFloat(content.y_var),
                       w);
    } else {
      EvalBlendSpace1D(content.samples_1d, ctx.GetFloat(content.x_var), w);
    }
    f32 weighted_dur = 0.0f;
    for (u32 i = 0; i < ns; ++i) {
      if (w[i] <= 1e-4f)
        continue;
      const std::string &cname = is_2d ? content.samples_2d[i].clip : content.samples_1d[i].clip;
      const i32 ci = ClipIndex(clip_map, cname);
      if (ci >= 0)
        weighted_dur += w[i] * clips[static_cast<u32>(ci)].duration;
    }
    if (weighted_dur > 1e-6f)
      dur = weighted_dur;
  }
  const f32 adv = dur > 1e-6f ? dt * eff / dur : dt * eff;
  return AdvancePhase(cur_phase, adv, content.loop);
}

/* Decide the active/transitioning state from variables + last frame's phase. No
   pose access, so this runs in the marking pass and lets us evaluate only the
   active state branch(es). */
void UpdateSMControl(const GraphNode &n, AnimGraphContext &ctx, u32 self, f32 dt,
                     const AnimGraphDef &def, const std::vector<assets::AnimationClip> &clips,
                     const base::StringMap<i32> &clip_map) {
  SmRuntime *sm_ptr = ctx.TrySmRuntime(self);
  if (!sm_ptr)
    return;
  SmRuntime &sm = *sm_ptr;
  const u32 nstates = static_cast<u32>(n.states.size());
  if (nstates == 0)
    return;

  /* Frame-0 initialization: enter the default state cleanly at state_time = 0
     and let it evaluate its initial pose before ticking transitions. */
  if (sm.current == U32_MAX) {
    sm.current = n.default_state < nstates ? n.default_state : 0;
    sm.state_time = 0.0f;
    sm.transition_dur = 0.0f;
    sm.transition_time = 0.0f;
    sm.prev = U32_MAX;
    sm.pending_inert = false;
    const u32 init_c = SmContent(n, sm.current);
    if (init_c != U32_MAX && init_c < def.nodes.size() && def.nodes[init_c].sync_group.empty())
      ctx.node_state[init_c].phase = 0.0f;
    return;
  }
  sm.state_time += dt;

  const u32 cc = SmContent(n, sm.current);
  /* Speculative advance of the current state's content-node phase so exit_time
     gates fire on the correct frame. Uses the content clip's own duration +
     loop flag (not the SM node's). */
  f32 phase = 0.0f;
  if (cc != U32_MAX && cc < def.nodes.size()) {
    const GraphNode &content = def.nodes[cc];
    const f32 cur_phase =
        content.sync_group.empty() ? ctx.node_state[cc].phase : ctx.sync_phase[content.sync_group];
    phase = SpeculativeStatePhase(content, cur_phase, ctx, clips, clip_map, dt);
  }

  for (const TransitionDesc &t : n.transitions) {
    const bool any = t.from == TransitionDesc::kAnyState;
    if (!any && t.from != sm.current)
      continue;
    if (t.to == sm.current || t.to >= nstates)
      continue;
    if (!any && t.exit_time > 0.0f && phase < t.exit_time)
      continue;
    if (!AllConditions(t.conditions, ctx))
      continue;

    ConsumeTriggers(t.conditions, ctx);
    sm.prev = sm.current;
    sm.current = t.to;
    sm.state_time = 0.0f;
    sm.transition_dur = t.duration;
    sm.transition_time = 0.0f;
    sm.mode = t.mode;
    sm.pending_inert = t.mode == TransitionMode::Inertialize && sm.has_hist && t.duration > 1e-6f;
    const u32 dst_c = SmContent(n, t.to);
    if (dst_c != U32_MAX && dst_c < def.nodes.size() && def.nodes[dst_c].sync_group.empty()) {
      ctx.node_state[dst_c].phase = 0.0f;
    }
    /* Frozen mode blends from the pose shown at the instant the transition
       starts. Snapshot it here (not lazily in OutputStateMachine) so a
       transition that interrupts an in-progress one re-captures the current
       pose instead of reusing the previous transition's stale one. */
    if (t.mode == TransitionMode::Frozen) {
      if (sm.has_hist)
        sm.frozen_pose = sm.out_prev;
      else
        sm.frozen_pose.joints.clear();
    }
    break;
  }

  if (sm.transition_dur > 0.0f) {
    sm.transition_time += dt;
    if (sm.transition_time >= sm.transition_dur) {
      sm.transition_dur = 0.0f;
      sm.prev = U32_MAX;
    }
  }
}

/* Produce the state machine's pose from its (now-evaluated) active inputs. */
void OutputStateMachine(const GraphNode &n, AnimGraphContext &ctx, u32 self,
                        const assets::SkeletonAsset &skel, f32 dt) {
  Pose &dst = ctx.node_pose[self];
  SmRuntime *sm_ptr = ctx.TrySmRuntime(self);
  if (!sm_ptr) {
    FillBindPose(skel, dst);
    return;
  }
  SmRuntime &sm = *sm_ptr;
  const u32 curc = SmContent(n, sm.current);

  if (sm.pending_inert && curc != U32_MAX) { /* target pose is ready now (topo order) */
    sm.inert.Begin(sm.out_prev, sm.out_prev2, sm.dt_prev > 1e-6f ? sm.dt_prev : dt,
                   ctx.node_pose[curc], sm.transition_dur);
    sm.pending_inert = false;
  }

  if (curc == U32_MAX) {
    FillBindPose(skel, dst);
  } else if (sm.transition_dur > 0.0f && sm.mode == TransitionMode::Frozen && sm.prev != U32_MAX) {
    /* frozen_pose was snapshotted at transition start (UpdateSMControl). Empty
       = no history to freeze (first-ever frame), so there's nothing to hold -
       snap straight to the target. */
    if (sm.frozen_pose.Empty()) {
      dst = ctx.node_pose[curc];
    } else {
      const f32 w = std::clamp(sm.transition_time / sm.transition_dur, 0.0f, 1.0f);
      Blend(dst, sm.frozen_pose, ctx.node_pose[curc], w);
    }
  } else if (sm.transition_dur > 0.0f && sm.mode == TransitionMode::CrossFade &&
             sm.prev != U32_MAX) {
    const u32 pc = SmContent(n, sm.prev);
    const f32 w = std::clamp(sm.transition_time / sm.transition_dur, 0.0f, 1.0f);
    if (pc != U32_MAX)
      Blend(dst, ctx.node_pose[pc], ctx.node_pose[curc], w);
    else
      dst = ctx.node_pose[curc];
  } else if (sm.mode == TransitionMode::Inertialize && sm.inert.Active()) {
    sm.inert.Apply(ctx.node_pose[curc], dt, dst);
  } else {
    dst = ctx.node_pose[curc];
  }

  /* Clear frozen snapshot when the transition ends. */
  if (sm.transition_dur <= 0.0f)
    sm.frozen_pose.joints.clear();

  sm.out_prev2 = sm.has_hist ? sm.out_prev : dst;
  sm.out_prev = dst;
  sm.dt_prev = dt;
  sm.has_hist = true;
}

void EvalLayered(const GraphNode &n, AnimGraphContext &ctx, u32 self,
                 const assets::SkeletonAsset &skel) {
  Pose &dst = ctx.node_pose[self];
  if (n.inputs.empty()) {
    FillBindPose(skel, dst);
    return;
  }
  dst = ctx.node_pose[n.inputs[0]]; /* base */

  Pose &bind = ctx.layer_bind;
  Pose &delta = ctx.layer_delta;
  bind.joints.clear(); /* force a re-fill for this node (additive layers share
                          the buffer) */
  for (u32 li = 0; li < n.layers.size(); ++li) {
    const u32 in_idx = li + 1;
    if (in_idx >= n.inputs.size())
      break;
    const LayerDesc &layer = n.layers[li];
    const f32 w = layer.weight_var.empty() ? 1.0f : ctx.GetFloat(layer.weight_var);
    if (w <= 0.0f)
      continue;
    const std::vector<f32> *mask = ctx.MaskByName(layer.mask);
    const Pose &overlay = ctx.node_pose[n.inputs[in_idx]];
    if (layer.additive) {
      if (bind.Empty())
        FillBindPose(skel, bind);
      MakeAdditive(delta, overlay, bind);
      ApplyAdditive(dst, dst, delta, w, mask);
    } else {
      BlendMasked(dst, dst, overlay, w, mask);
    }
  }
}

void EvalAdditive(const GraphNode &n, AnimGraphContext &ctx, u32 self,
                  const assets::SkeletonAsset &skel) {
  Pose &dst = ctx.node_pose[self];
  if (n.inputs.empty()) {
    FillBindPose(skel, dst);
    return;
  }
  dst = ctx.node_pose[n.inputs[0]];
  if (n.inputs.size() < 2)
    return;
  const f32 w = n.weight_var.empty() ? 1.0f : ctx.GetFloat(n.weight_var);
  Pose &bind = ctx.layer_bind;
  Pose &delta = ctx.layer_delta;
  FillBindPose(skel, bind);
  MakeAdditive(delta, ctx.node_pose[n.inputs[1]], bind);
  ApplyAdditive(dst, dst, delta, w, ctx.MaskByName(n.mask));
}

void EvalIK(const GraphNode &n, AnimGraphContext &ctx, u32 self, const assets::SkeletonAsset &skel,
            f32 dt) {
  Pose &dst = ctx.node_pose[self];
  if (n.inputs.empty()) {
    FillBindPose(skel, dst);
    return;
  }
  dst = ctx.node_pose[n.inputs[0]];
  const f32 w = n.weight_var.empty() ? 1.0f : ctx.GetFloat(n.weight_var);

  if (n.kind == NodeKind::LookAt) {
    const u32 j = ctx.JointIndexCached(skel, n.joint_a);
    if (j != U32_MAX)
      SolveLookAt(skel, dst, j, ctx.GetVec3(n.target_var), n.look_axis, w, n.look_max_angle_rad,
                  &ctx.ik_workspace);
    return;
  }

  if (n.kind == NodeKind::Fabrik) {
    FabrikConfig &cfg = ctx.fabrik_scratch;
    cfg.chain_joints.clear();
    for (const std::string &joint : n.chain_joints) {
      const u32 j = ctx.JointIndexCached(skel, joint);
      if (j == U32_MAX)
        return;
      cfg.chain_joints.push_back(j);
    }
    cfg.target_world = ctx.GetVec3(n.target_var);
    cfg.max_iterations = std::min(n.fabrik_iterations, kMaxFabrikIterations);
    cfg.tolerance = n.fabrik_tolerance;
    cfg.weight = w;
    (void)SolveFABRIK(skel, dst, glm::mat4(1.0f), cfg, &ctx.ik_workspace);
    return;
  }

  const auto solve = [&](const std::string &a, const std::string &b, const std::string &c,
                         const std::string &target_var) {
    const u32 ja = ctx.JointIndexCached(skel, a), jb = ctx.JointIndexCached(skel, b),
              jc = ctx.JointIndexCached(skel, c);
    if (ja == U32_MAX || jb == U32_MAX || jc == U32_MAX)
      return;
    const glm::vec3 pole = n.pole_var.empty() ? glm::vec3(0.0f) : ctx.GetVec3(n.pole_var);
    SolveTwoBoneIK(skel, dst, ja, jb, jc, ctx.GetVec3(target_var), pole, w, &ctx.ik_workspace);
  };

  if (n.kind == NodeKind::FootIK) {
    /* Ground-aware FootIK with locking: the game writes the foot targets
       (typically from a ground raycast) into target_var/target_var2; the
       target's Y doubles as ground level, and the entity's FootIKRunState keeps
       a planted foot locked across frames. */
    const glm::vec3 t1 = ctx.GetVec3(n.target_var);
    const glm::vec3 t2 = ctx.GetVec3(n.target_var2);
    const glm::vec3 pl = n.pole_var.empty() ? glm::vec3(0.0f) : ctx.GetVec3(n.pole_var);
    const u32 ja = ctx.JointIndexCached(skel, n.joint_a);
    const u32 jb = ctx.JointIndexCached(skel, n.joint_b);
    const u32 jc = ctx.JointIndexCached(skel, n.joint_c);
    const u32 ja2 = ctx.JointIndexCached(skel, n.joint_a2);
    const u32 jb2 = ctx.JointIndexCached(skel, n.joint_b2);
    const u32 jc2 = ctx.JointIndexCached(skel, n.joint_c2);
    SolveFootIK(skel, dst, ja, jb, jc, ja2, jb2, jc2, t1, t2, pl, w, t1.y, t2.y,
                n.foot_lock_distance, n.foot_unlock_speed, ctx.foot_ik, dt, ctx.character_world,
                &ctx.ik_workspace);
  } else {
    solve(n.joint_a, n.joint_b, n.joint_c, n.target_var);
  }
}

} /* namespace */

u32 AnimGraphContext::JointIndexCached(const assets::SkeletonAsset &skel, std::string_view name) {
  if (name.empty())
    return U32_MAX;
  const auto it = joint_cache.find(name);
  if (it != joint_cache.end())
    return it->second;
  /* Populate on first lookup against this skeleton. */
  for (u32 j = 0; j < skel.JointCount(); ++j)
    if (skel.joint_names[j] == name) {
      joint_cache.emplace(std::string(name), j);
      return j;
    }
  return U32_MAX;
}

void Evaluate(const AnimGraphDef &def, AnimGraphContext &ctx, const assets::SkeletonAsset &skel,
              const std::vector<assets::AnimationClip> &clips, f32 dt) {
  if (!ctx.initialized || ctx.def_id != def.id || ctx.node_state.size() != def.nodes.size() ||
      ctx.node_to_sm_index.size() != def.nodes.size())
    ctx.Init(def);
  if (def.result_index >= def.nodes.size()) {
    ctx.output.Resize(0);
    ctx.notifies.clear();
    ctx.root_motion_set = false;
    return;
  }
  for (auto &item : ctx.sync_ticked)
    item.second = 0;           /* sync-group leaders advance once per frame */
  ctx.root_motion_set = false; /* set by a root_motion-flagged source this frame */
  ctx.notifies.clear();        /* fresh per-frame notify stream */

  if (!ctx.masks_resolved) { /* resolve bone masks against this skeleton once */
    for (u32 i = 0; i < def.masks.size(); ++i)
      ResolveBoneMask(def.masks[i], skel, ctx.mask_weights[i]);
    ctx.masks_resolved = true;
  }

  /* Cached name -> clip index map; rebuilt only when the clip list itself
   * changes. */
  if (ctx.clip_map_src != static_cast<const void *>(clips.data()) ||
      ctx.clip_map_count != clips.size()) {
    ctx.clip_map.clear();
    ctx.clip_map.reserve(clips.size());
    for (u32 i = 0; i < clips.size(); ++i)
      ctx.clip_map[clips[i].name] = static_cast<i32>(i);
    ctx.clip_map_src = clips.data();
    ctx.clip_map_count = clips.size();
  }
  const auto &clip_map = ctx.clip_map;

  /* Active-set pass: mark only the nodes reachable from Result. State machines
     run their control logic here and expose only their active state branch(es),
     so inactive states are never sampled - that (with inertialized transitions)
     is the evaluation cost win. */
  std::vector<u8> &active = ctx.active_scratch;
  active.assign(def.nodes.size(), 0);
  {
    /* Depth first in input order, because a state machine consumes the triggers that later ones
       test. The stack is explicit, as the length of an input chain comes from a file; the buffer
       spares ordinary graphs a heap allocation per frame. */
    std::array<std::byte, 2048> buffer;
    std::pmr::monotonic_buffer_resource memory(buffer.data(), buffer.size());
    std::pmr::vector<u32> pending(&memory);
    pending.reserve(buffer.size() / sizeof(u32) / 2u);
    const auto visit = [&](u32 idx) {
      if (idx < def.nodes.size() && !active[idx])
        pending.push_back(idx);
    };
    visit(def.result_index);
    while (!pending.empty()) {
      const u32 idx = pending.back();
      pending.pop_back();
      if (active[idx])
        continue;
      active[idx] = 1;
      const GraphNode &node = def.nodes[idx];
      if (node.kind != NodeKind::StateMachine) {
        for (u64 i = node.inputs.size(); i-- > 0;)
          visit(node.inputs[i]);
        continue;
      }
      UpdateSMControl(node, ctx, idx, dt, def, clips, clip_map);
      if (const SmRuntime *sm = ctx.TrySmRuntime(idx)) {
        if (sm->transition_dur > 0.0f && sm->mode == TransitionMode::CrossFade &&
            sm->prev != U32_MAX)
          visit(SmContent(node, sm->prev));
        visit(SmContent(node, sm->current)); /* on top, so it goes first */
      }
    }
  }

  for (u32 i = 0; i < def.nodes.size(); ++i) {
    if (!active[i])
      continue; /* culled: not reachable / inactive state branch */
    const GraphNode &node = def.nodes[i];
    Pose &dst = ctx.node_pose[i];

    switch (node.kind) {
    case NodeKind::ClipSampler:
    case NodeKind::BlendSpace1D:
    case NodeKind::BlendSpace2D:
      EvalSource(node, ctx.node_state[i], skel, clips, clip_map, ctx, dt, dst);
      break;

    case NodeKind::Blend: {
      if (node.inputs.size() >= 2) {
        const f32 wgt =
            std::clamp(node.weight_var.empty() ? 0.0f : ctx.GetFloat(node.weight_var), 0.0f, 1.0f);
        Blend(dst, ctx.node_pose[node.inputs[0]], ctx.node_pose[node.inputs[1]], wgt);
      } else if (node.inputs.size() == 1) {
        dst = ctx.node_pose[node.inputs[0]];
      } else {
        FillBindPose(skel, dst);
      }
      break;
    }

    case NodeKind::StateMachine:
      OutputStateMachine(node, ctx, i, skel, dt);
      break;

    case NodeKind::LayeredBlend:
      EvalLayered(node, ctx, i, skel);
      break;

    case NodeKind::Additive:
      EvalAdditive(node, ctx, i, skel);
      break;

    case NodeKind::TwoBoneIK:
    case NodeKind::FootIK:
    case NodeKind::LookAt:
    case NodeKind::Fabrik:
      EvalIK(node, ctx, i, skel, dt);
      break;

    case NodeKind::RefPose:
      FillBindPose(skel, dst);
      break;

    case NodeKind::Result:
      if (!node.inputs.empty())
        dst = ctx.node_pose[node.inputs[0]];
      else
        FillBindPose(skel, dst);
      break;
    }
  }

  ctx.output = ctx.node_pose[def.result_index];

  /* Triggers are one-shot: visible for this tick's transitions, then
   * auto-reset. */
  std::fill(ctx.triggers.begin(), ctx.triggers.end(), 0);
}

} /* namespace mosaic::animation */
