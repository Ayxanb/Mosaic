#include <mosaic/animation/ik.hpp>
#include <mosaic/math/math.hpp>

#include <glm/gtc/quaternion.hpp>
#include <glm/gtx/quaternion.hpp> /* glm::rotation, glm::slerp */

#include <algorithm>
#include <array>
#include <cmath>
#include <span>

namespace mosaic::animation {

namespace {

/* Recompute a single joint's model-space transform assuming its parent is
   already up to date in `model`. */
void ComputeSingleJointModel(const assets::SkeletonAsset &skel, const Pose &pose,
                             std::vector<glm::mat4> &model, u32 j) {
  const u32 jc = skel.JointCount();
  if (j >= jc || j >= model.size())
    return;
  const bool hp = skel.node_prefix.size() == jc;
  const glm::mat4 local = (j < pose.Size()) ? Compose(pose[j]) : glm::mat4(1.0f);
  const glm::mat4 eff = hp ? skel.node_prefix[j] * local : local;
  const i32 par = skel.parent_indices[j];
  model[j] = (par >= 0) ? model[static_cast<u32>(par)] * eff : eff;
}

/* Recompute model-space transforms for `joint` and all of its ancestors up to
   the skeleton root in O(depth) instead of O(J). */
void ComputeJointWithAncestors(const assets::SkeletonAsset &skel, const Pose &pose, IkWorkspace &ws,
                               u32 joint) {
  const u32 jc = skel.JointCount();
  if (joint >= jc)
    return;
  if (ws.model.size() < jc)
    ws.model.resize(jc, glm::mat4(1.0f));

  ws.ancestors.clear();
  i32 cur = static_cast<i32>(joint);
  for (u32 steps = 0; cur >= 0 && static_cast<u32>(cur) < jc && steps < jc; ++steps) {
    ws.ancestors.push_back(static_cast<u32>(cur));
    cur = skel.parent_indices[static_cast<u32>(cur)];
  }
  for (std::size_t k = ws.ancestors.size(); k > 0; --k) {
    ComputeSingleJointModel(skel, pose, ws.model, ws.ancestors[k - 1]);
  }
}

/* Update model-space transforms strictly along the link from `anchor` (already
   valid in `ws.model`) down to `descendant`, refreshing any intermediate joints
   such as twist bones. */
void UpdateChainLink(const assets::SkeletonAsset &skel, const Pose &pose, IkWorkspace &ws,
                     u32 anchor, u32 descendant) {
  const u32 jc = skel.JointCount();
  if (descendant >= jc || ws.model.size() < jc)
    return;

  const i32 direct_par = skel.parent_indices[descendant];
  if (direct_par >= 0 && static_cast<u32>(direct_par) == anchor) {
    ComputeSingleJointModel(skel, pose, ws.model, descendant);
    return;
  }

  ws.path_buf.clear();
  ws.path_buf.push_back(descendant);
  i32 cur = direct_par;
  for (u32 steps = 0;
       cur >= 0 && static_cast<u32>(cur) < jc && static_cast<u32>(cur) != anchor && steps < jc;
       ++steps) {
    ws.path_buf.push_back(static_cast<u32>(cur));
    cur = skel.parent_indices[static_cast<u32>(cur)];
  }
  for (std::size_t k = ws.path_buf.size(); k > 0; --k) {
    ComputeSingleJointModel(skel, pose, ws.model, ws.path_buf[k - 1]);
  }
}

/* Incremental chain FK helper: recomputes model transforms ONLY along the
   affected kinematic chain (and any intermediate helper joints between chain
   links) in O(L_chain), avoiding full-skeleton O(J) passes. Assumes the parent
   of `chain_indices[0]` is already valid in `ws.model`. */
void UpdateChainModel(const assets::SkeletonAsset &skel, const Pose &local_pose, IkWorkspace &ws,
                      std::span<const u32> chain_indices) {
  const u32 jc = skel.JointCount();
  if (chain_indices.empty() || ws.model.size() < jc)
    return;

  const u32 root_joint = chain_indices.front();
  if (root_joint >= jc)
    return;
  ComputeSingleJointModel(skel, local_pose, ws.model, root_joint);

  for (std::size_t idx = 1; idx < chain_indices.size(); ++idx) {
    UpdateChainLink(skel, local_pose, ws, chain_indices[idx - 1], chain_indices[idx]);
  }
}

glm::quat PrefixRot(const assets::SkeletonAsset &skel, u32 j) {
  return skel.node_prefix.size() == skel.JointCount()
             ? mosaic::math::RotationFromMat3(glm::mat3(skel.node_prefix[j]))
             : glm::quat(1, 0, 0, 0);
}

/* Apply a world-space rotation to joint `j`, writing the equivalent local
 * rotation back. */
void RotateJointWorld(const assets::SkeletonAsset &skel, const std::vector<glm::mat4> &model,
                      Pose &pose, u32 j, glm::quat world_rot) {
  const glm::quat w_new = world_rot * mosaic::math::RotationFromMat3(glm::mat3(model[j]));
  const i32 par = skel.parent_indices[j];
  const glm::quat w_par =
      par >= 0 ? mosaic::math::RotationFromMat3(glm::mat3(model[static_cast<u32>(par)]))
               : glm::quat(1, 0, 0, 0);
  pose[j].r = glm::normalize(glm::inverse(PrefixRot(skel, j)) * glm::inverse(w_par) * w_new);
}

/* Analytic two-bone IK using a pre-populated model-space scratch buffer `M`.
   Uses incremental chain FK updates (O(L_chain)) instead of full-skeleton
   ComputeModel passes. */
void SolveTwoBoneIKWithModel(const assets::SkeletonAsset &skel, Pose &pose, IkWorkspace &ws, u32 a,
                             u32 b, u32 c, glm::vec3 target, glm::vec3 pole, f32 weight) {
  auto &M = ws.model;
  const glm::quat orig_a = pose[a].r, orig_b = pose[b].r;

  glm::vec3 pa(M[a][3]), pb(M[b][3]), pc(M[c][3]);
  const f32 lab = glm::length(pb - pa);
  const f32 lcb = glm::length(pc - pb);
  if (lab < 1e-5f || lcb < 1e-5f)
    return;
  const f32 lat = std::clamp(glm::length(target - pa), 1e-4f, lab + lcb - 1e-4f);

  /* Bend the knee so |a->c| == lat (law of cosines). Hinge about the current
   * bend normal. */
  const f32 cur_knee = std::acos(
      std::clamp(glm::dot(glm::normalize(pa - pb), glm::normalize(pc - pb)), -1.0f, 1.0f));
  const f32 want_knee =
      std::acos(std::clamp((lab * lab + lcb * lcb - lat * lat) / (2.0f * lab * lcb), -1.0f, 1.0f));
  glm::vec3 hinge = glm::cross(pa - pb, pc - pb);
  if (glm::length(hinge) < 1e-5f)
    hinge = glm::cross(pc - pb, glm::vec3(0, 0, 1));
  if (glm::length(hinge) < 1e-5f)
    hinge = glm::cross(pc - pb, glm::vec3(0, 1, 0));
  hinge = glm::normalize(hinge);
  RotateJointWorld(skel, M, pose, b, glm::angleAxis(want_knee - cur_knee, hinge));

  /* Incrementally refresh only b -> c before swinging the root joint a. */
  const std::array<u32, 2> bc_chain{b, c};
  UpdateChainModel(skel, pose, ws, bc_chain);

  pa = glm::vec3(M[a][3]);
  pc = glm::vec3(M[c][3]);
  if (glm::length(pc - pa) > 1e-5f && glm::length(target - pa) > 1e-5f)
    RotateJointWorld(skel, M, pose, a,
                     glm::rotation(glm::normalize(pc - pa), glm::normalize(target - pa)));

  /* Pole: twist the root around the limb axis so the knee faces the pole. */
  if (glm::dot(pole, pole) > 1e-6f && glm::length(target - pa) > 1e-5f) {
    const std::array<u32, 2> ab_chain{a, b};
    UpdateChainModel(skel, pose, ws, ab_chain);
    pa = glm::vec3(M[a][3]);
    pb = glm::vec3(M[b][3]);
    const glm::vec3 limb = glm::normalize(target - pa);
    glm::vec3 cur = (pb - pa) - limb * glm::dot(pb - pa, limb);
    glm::vec3 want = (pole - pa) - limb * glm::dot(pole - pa, limb);
    if (glm::length(cur) > 1e-5f && glm::length(want) > 1e-5f) {
      cur = glm::normalize(cur);
      want = glm::normalize(want);
      f32 ang = std::acos(std::clamp(glm::dot(cur, want), -1.0f, 1.0f));
      if (glm::dot(glm::cross(cur, want), limb) < 0.0f)
        ang = -ang;
      RotateJointWorld(skel, M, pose, a, glm::angleAxis(ang, limb));
    }
  }

  /* Blend the solve onto the input pose by weight. */
  pose[a].r = glm::normalize(glm::slerp(orig_a, pose[a].r, weight));
  pose[b].r = glm::normalize(glm::slerp(orig_b, pose[b].r, weight));
}

/* Find the shared pelvis/root joint (lowest common ancestor of thigh joints
   a and a2, or parent of a for a single leg, falling back to joint 0). */
u32 FindPelvisJoint(const assets::SkeletonAsset &skel, u32 a, u32 a2) {
  const u32 jc = skel.JointCount();
  if (jc == 0 || a >= skel.parent_indices.size())
    return 0u;

  const i32 pa = skel.parent_indices[a];
  if (a2 >= jc || a2 >= skel.parent_indices.size())
    return pa >= 0 ? static_cast<u32>(pa) : 0u;

  const i32 pa2 = skel.parent_indices[a2];
  if (pa >= 0 && pa == pa2)
    return static_cast<u32>(pa);

  i32 cur_a = pa;
  for (u32 depth_a = 0; cur_a >= 0 && static_cast<u32>(cur_a) < jc && depth_a < jc; ++depth_a) {
    i32 cur_b = pa2;
    for (u32 depth_b = 0; cur_b >= 0 && static_cast<u32>(cur_b) < jc && depth_b < jc; ++depth_b) {
      if (cur_a == cur_b)
        return static_cast<u32>(cur_a);
      cur_b = skel.parent_indices[static_cast<u32>(cur_b)];
    }
    cur_a = skel.parent_indices[static_cast<u32>(cur_a)];
  }
  return 0u;
}

} /* namespace */

void SolveTwoBoneIK(const assets::SkeletonAsset &skel, Pose &pose, u32 a, u32 b, u32 c,
                    glm::vec3 target, glm::vec3 pole, f32 weight, IkWorkspace *workspace) {
  const u32 jc = skel.JointCount();
  if (pose.Size() < jc || skel.parent_indices.size() < jc || a >= jc || b >= jc || c >= jc ||
      weight <= 0.0f)
    return;

  IkWorkspace local_ws;
  IkWorkspace &ws = workspace ? *workspace : local_ws;
  ComputeJointWithAncestors(skel, pose, ws, a);
  const std::array<u32, 3> leg_chain{a, b, c};
  UpdateChainModel(skel, pose, ws, leg_chain);

  SolveTwoBoneIKWithModel(skel, pose, ws, a, b, c, target, pole, weight);
}

void SolveLookAt(const assets::SkeletonAsset &skel, Pose &pose, u32 joint, glm::vec3 target,
                 glm::vec3 local_forward, f32 weight, f32 max_angle_rad, IkWorkspace *workspace) {
  const u32 jc = skel.JointCount();
  if (pose.Size() < jc || skel.parent_indices.size() < jc || joint >= jc || weight <= 0.0f)
    return;

  const glm::quat orig = pose[joint].r;
  IkWorkspace local_ws;
  IkWorkspace &ws = workspace ? *workspace : local_ws;
  auto &M = ws.model;
  ComputeJointWithAncestors(skel, pose, ws, joint);
  const glm::vec3 pj(M[joint][3]);
  if (glm::length(target - pj) < 1e-5f || glm::length(local_forward) < 1e-5f)
    return;

  const glm::quat wj = mosaic::math::RotationFromMat3(glm::mat3(M[joint]));
  const glm::vec3 fwd = glm::normalize(wj * glm::normalize(local_forward));
  const glm::vec3 desired = glm::normalize(target - pj);
  const f32 dot_val = std::clamp(glm::dot(fwd, desired), -1.0f, 1.0f);
  const f32 full_angle = std::acos(dot_val);
  glm::quat delta = glm::rotation(fwd, desired);
  if (max_angle_rad >= 0.0f && full_angle > max_angle_rad && full_angle > 1e-5f) {
    glm::vec3 axis = glm::cross(fwd, desired);
    if (glm::length(axis) < 1e-5f) {
      axis = std::abs(fwd.y) < 0.99f ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
      axis = glm::normalize(glm::cross(fwd, axis));
    } else {
      axis = glm::normalize(axis);
    }
    delta = glm::angleAxis(max_angle_rad, axis);
  }
  RotateJointWorld(skel, M, pose, joint, delta);

  pose[joint].r = glm::normalize(glm::slerp(orig, pose[joint].r, weight));
}

bool SolveFABRIK(const assets::SkeletonAsset &skel, Pose &pose, const glm::mat4 &model_transform,
                 const FabrikConfig &cfg, IkWorkspace *workspace) {
  const u32 jc = skel.JointCount();
  const std::size_t n = cfg.chain_joints.size();
  if (pose.Size() < jc || skel.parent_indices.size() < jc || n < 2 || cfg.weight <= 0.0f)
    return false;
  for (u32 j : cfg.chain_joints) {
    if (j >= jc)
      return false;
  }

  IkWorkspace local_ws;
  IkWorkspace &ws = workspace ? *workspace : local_ws;

  auto &orig_rots = ws.orig_rots;
  orig_rots.resize(n);
  for (std::size_t i = 0; i < n; ++i)
    orig_rots[i] = pose[cfg.chain_joints[i]].r;

  auto &M = ws.model;
  ComputeJointWithAncestors(skel, pose, ws, cfg.chain_joints[0]);
  UpdateChainModel(skel, pose, ws, cfg.chain_joints);

  const glm::mat4 inv_model = glm::inverse(model_transform);
  const glm::vec3 target = glm::vec3(inv_model * glm::vec4(cfg.target_world, 1.0f));

  auto &pts = ws.pts;
  pts.resize(n);
  for (std::size_t i = 0; i < n; ++i)
    pts[i] = glm::vec3(M[cfg.chain_joints[i]][3]);

  auto &lengths = ws.lengths;
  lengths.resize(n - 1);
  f32 total_len = 0.0f;
  for (std::size_t i = 0; i + 1 < n; ++i) {
    lengths[i] = glm::length(pts[i + 1] - pts[i]);
    total_len += lengths[i];
  }
  if (total_len < 1e-5f)
    return false;

  const glm::vec3 root_pos = pts[0];
  const f32 tol_sq = cfg.tolerance * cfg.tolerance;
  const glm::vec3 to_target = target - root_pos;
  const f32 dist_sq = glm::length2(to_target);
  bool converged = false;
  if (dist_sq >= total_len * total_len) {
    const glm::vec3 dir = to_target / std::sqrt(dist_sq);
    for (std::size_t i = 0; i + 1 < n; ++i)
      pts[i + 1] = pts[i] + dir * lengths[i];
    converged = glm::length2(pts[n - 1] - target) <= tol_sq;
  } else {
    const u32 iters = std::max(cfg.max_iterations, 1u);
    for (u32 it = 0; it < iters; ++it) {
      if (glm::length2(pts[n - 1] - target) <= tol_sq) {
        converged = true;
        break;
      }
      /* Backward pass: pull end effector to target */
      pts[n - 1] = target;
      for (std::size_t i = n - 1; i > 0; --i) {
        const glm::vec3 d = pts[i - 1] - pts[i];
        const f32 l = glm::length(d);
        if (l > 1e-6f)
          pts[i - 1] = pts[i] + (d / l) * lengths[i - 1];
      }
      /* Forward pass: re-anchor root */
      pts[0] = root_pos;
      for (std::size_t i = 0; i + 1 < n; ++i) {
        const glm::vec3 d = pts[i + 1] - pts[i];
        const f32 l = glm::length(d);
        if (l > 1e-6f)
          pts[i + 1] = pts[i] + (d / l) * lengths[i];
      }
    }
    if (!converged)
      converged = glm::length2(pts[n - 1] - target) <= tol_sq;
  }

  /* Apply solved joint directions back into local rotations using O(L_chain)
     incremental chain FK updates instead of O(n * J) full-skeleton passes. */
  for (std::size_t i = 0; i + 1 < n; ++i) {
    const u32 j_curr = cfg.chain_joints[i];
    const u32 j_next = cfg.chain_joints[i + 1];
    if (i > 0) {
      UpdateChainLink(skel, pose, ws, cfg.chain_joints[i - 1], j_curr);
      UpdateChainLink(skel, pose, ws, j_curr, j_next);
    }
    const glm::vec3 cur_dir = glm::vec3(M[j_next][3]) - glm::vec3(M[j_curr][3]);
    const glm::vec3 new_dir = pts[i + 1] - glm::vec3(M[j_curr][3]);
    if (glm::length(cur_dir) > 1e-5f && glm::length(new_dir) > 1e-5f) {
      const glm::quat delta = glm::rotation(glm::normalize(cur_dir), glm::normalize(new_dir));
      RotateJointWorld(skel, M, pose, j_curr, delta);
      ComputeSingleJointModel(skel, pose, M, j_curr);
    }
  }

  const f32 w = std::clamp(cfg.weight, 0.0f, 1.0f);
  if (w < 1.0f) {
    for (std::size_t i = 0; i + 1 < n; ++i) {
      const u32 j = cfg.chain_joints[i];
      pose[j].r = glm::normalize(glm::slerp(orig_rots[i], pose[j].r, w));
    }
  }
  return converged;
}

void SolveFootIK(const assets::SkeletonAsset &skel, Pose &pose, u32 a, u32 b, u32 c, u32 a2, u32 b2,
                 u32 c2, glm::vec3 target, glm::vec3 target2, glm::vec3 pole, f32 weight,
                 f32 ground_y, f32 ground_y2, f32 lock_distance, f32 unlock_speed,
                 FootIKRunState &state, f32 dt, const glm::mat4 &character_world,
                 IkWorkspace *workspace) {
  const u32 jc = skel.JointCount();
  if (pose.Size() < jc || skel.parent_indices.size() < jc || a >= jc || b >= jc || c >= jc ||
      weight <= 0.0f)
    return;

  const bool has_right = (a2 < jc && b2 < jc && c2 < jc);
  const u32 pelvis = FindPelvisJoint(skel, a, a2);

  IkWorkspace local_ws;
  IkWorkspace &ws = workspace ? *workspace : local_ws;
  auto &M = ws.model;
  ComputeJointWithAncestors(skel, pose, ws, pelvis);
  const std::array<u32, 4> left_chain{pelvis, a, b, c};
  UpdateChainModel(skel, pose, ws, left_chain);
  if (has_right) {
    const std::array<u32, 4> right_chain{pelvis, a2, b2, c2};
    UpdateChainModel(skel, pose, ws, right_chain);
  }

  const glm::mat4 inv_character_world = glm::inverse(character_world);

  /* Conditionally lock one foot in world space, returning the model-space IK
     target for the leg chain. */
  const auto lock_foot = [&](FootIKFootState &fs, u32 end_joint, glm::vec3 tgt,
                             f32 gy) -> glm::vec3 {
    if (end_joint >= M.size())
      return tgt;
    const glm::vec3 foot_model(M[end_joint][3]);
    const glm::vec3 tgt_world(character_world * glm::vec4(tgt, 1.0f));

    const bool near_ground = (foot_model.y - gy) < lock_distance;
    const f32 unlock_dur = unlock_speed > 1e-6f ? 1.0f / unlock_speed : 0.0f;

    if (near_ground && !fs.locked && fs.unlock_t <= 0.0f) {
      fs.locked = true;
      const glm::vec3 snapped_model(foot_model.x, gy, foot_model.z);
      fs.plant_pos = glm::vec3(character_world * glm::vec4(snapped_model, 1.0f));
      fs.plant_time = 0.0f;
      fs.unlock_t = 0.0f;
    } else if (fs.locked) {
      /* Check if the world-space target has drifted too far from the plant. */
      const f32 drift =
          glm::length(glm::vec2(tgt_world.x - fs.plant_pos.x, tgt_world.z - fs.plant_pos.z));
      if (drift > lock_distance) {
        fs.unlock_t += dt;
        if (fs.unlock_t >= unlock_dur) {
          fs.locked = false;
          fs.plant_pos = glm::vec3(0.0f);
        }
      } else {
        fs.unlock_t = std::max(0.0f, fs.unlock_t - dt * 2.0f); /* re-settle */
      }
      fs.plant_time += dt;
    }

    if (fs.locked) {
      /* Transform locked world-space plant back to model space and blend. */
      const glm::vec3 plant_model(inv_character_world * glm::vec4(fs.plant_pos, 1.0f));
      const f32 unlock_blend =
          unlock_dur > 1e-6f ? std::clamp(fs.unlock_t / unlock_dur, 0.0f, 1.0f) : 0.0f;
      return glm::mix(plant_model, tgt, unlock_blend);
    }

    /* Decay the unlock cooldown so the foot can re-lock after returning to
     * ground. */
    fs.unlock_t = std::max(0.0f, fs.unlock_t - dt);
    return tgt;
  };

  const glm::vec3 left_tgt = lock_foot(state.left, c, target, ground_y);
  const glm::vec3 right_tgt = lock_foot(state.right, c2, target2, ground_y2);

  /* Shared pelvis/root offset: lower the common ancestor of both thighs once so
     feet can reach the ground without detaching the legs from the pelvis. */
  const auto leg_excess = [&](u32 thigh, u32 knee, u32 foot, const glm::vec3 &foot_target,
                              f32 gy) -> f32 {
    if (thigh >= M.size() || knee >= M.size() || foot >= M.size())
      return 0.0f;
    const glm::vec3 pa(M[thigh][3]);
    const glm::vec3 pb(M[knee][3]);
    const glm::vec3 pc(M[foot][3]);
    const f32 max_reach = (glm::length(pb - pa) + glm::length(pc - pb)) * 0.98f;
    const f32 dist = glm::length(foot_target - pa);
    if (max_reach > 0.02f && foot_target.y <= gy + 0.05f && dist > max_reach)
      return dist - max_reach;
    return 0.0f;
  };

  if (pelvis < jc && pelvis < pose.Size()) {
    f32 max_excess = leg_excess(a, b, c, left_tgt, ground_y);
    if (has_right)
      max_excess = std::max(max_excess, leg_excess(a2, b2, c2, right_tgt, ground_y2));
    if (max_excess > 0.0f) {
      /* Transform the model-space vertical pelvis drop into the pelvis joint's
         local coordinate frame (accounting for parent rotation/scale and any
         node_prefix). */
      const i32 pelvis_par = skel.parent_indices[pelvis];
      glm::mat4 parent_to_model = (pelvis_par >= 0 && static_cast<u32>(pelvis_par) < M.size())
                                      ? M[static_cast<u32>(pelvis_par)]
                                      : glm::mat4(1.0f);
      if (skel.node_prefix.size() == jc)
        parent_to_model = parent_to_model * skel.node_prefix[pelvis];
      const glm::mat3 basis(parent_to_model);
      const glm::vec3 delta_model(0.0f, -max_excess * weight, 0.0f);
      const f32 det = glm::determinant(basis);
      const glm::vec3 delta_local =
          std::abs(det) > 1e-8f ? glm::inverse(basis) * delta_model : delta_model;
      pose[pelvis].t += delta_local;
      /* Propagate pelvis drop only down the active leg chains (O(L_chain)). */
      UpdateChainModel(skel, pose, ws, left_chain);
      if (has_right) {
        const std::array<u32, 4> right_chain{pelvis, a2, b2, c2};
        UpdateChainModel(skel, pose, ws, right_chain);
      }
    }
  }

  SolveTwoBoneIKWithModel(skel, pose, ws, a, b, c, left_tgt, pole, weight);
  if (has_right)
    SolveTwoBoneIKWithModel(skel, pose, ws, a2, b2, c2, right_tgt, pole, weight);
}

} /* namespace mosaic::animation */
