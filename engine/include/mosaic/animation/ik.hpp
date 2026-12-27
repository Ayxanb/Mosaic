#pragma once

// Inverse kinematics that operate on a local-space Pose. The solvers run a
// partial forward kinematics to get model-space joint transforms, solve
// analytically, then write the corrected local rotations back (blended by
// `weight`). Two-bone IK is the workhorse for arms/legs and the building block
// for foot placement; LookAt aims a single joint (head/aim).

#include <mosaic/animation/pose.hpp>
#include <mosaic/assets/skeleton.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <vector>

namespace mosaic::animation {

/// Reusable scratch buffers for IK solvers (owned by AnimGraphContext or a system-local workspace
/// to avoid per-call heap allocations and hidden TLS).
struct IkWorkspace {
  std::vector<glm::mat4> model;
  std::vector<u32> ancestors;
  std::vector<u32> path_buf;
  std::vector<glm::quat> orig_rots;
  std::vector<glm::vec3> pts;
  std::vector<f32> lengths;
};

/// Analytic two-bone IK over the chain a (root), b (mid), c (end): bends b so c reaches `target` in
/// model space, then twists toward the point `pole` ({0,0,0} to skip), blended by `weight`. Does
/// nothing for bad joint indices or a pose smaller than the skeleton.
MOSAIC_ANIMATION_API void SolveTwoBoneIK(const assets::SkeletonAsset &skel, Pose &pose, u32 a,
                                         u32 b, u32 c, glm::vec3 target, glm::vec3 pole, f32 weight,
                                         IkWorkspace *workspace = nullptr);

/// Rotate `joint` so its `local_forward` axis points at `target` (model space), blended by weight.
MOSAIC_ANIMATION_API void SolveLookAt(const assets::SkeletonAsset &skel, Pose &pose, u32 joint,
                                      glm::vec3 target, glm::vec3 local_forward, f32 weight,
                                      f32 max_angle_rad = 3.14159265f,
                                      IkWorkspace *workspace = nullptr);

/// Iterative FABRIK over a parent-to-child chain of at least two joints. target_world is mapped to
/// model space by the inverse of the model_transform given to the solver; tolerance is a distance.
struct FabrikConfig {
  std::vector<u32> chain_joints;
  glm::vec3 target_world{0.0f, 0.0f, 0.0f};
  u32 max_iterations = 10u;
  f32 tolerance = 0.005f;
  f32 weight = 1.0f;
};

/// Returns true when the unblended solution reached within tolerance.
MOSAIC_ANIMATION_API bool SolveFABRIK(const assets::SkeletonAsset &skel, Pose &pose,
                                      const glm::mat4 &model_transform, const FabrikConfig &cfg,
                                      IkWorkspace *workspace = nullptr);

/// Per-foot lock state so a planted foot stays in place while the body moves.
struct FootIKFootState {
  bool locked = false;
  glm::vec3 plant_pos{0.0f}; // world-space locked position
  f32 plant_time = 0.0f;
  f32 unlock_t = 0.0f; // blend-out timer when unlocking
};

/// Per-entity runtime state (stored in AnimGraphContext).
struct FootIKRunState {
  FootIKFootState left;
  FootIKFootState right;
};

/// Two-bone IK for both legs with ground locking. `target` and `target2` are model-space ankle
/// targets and `ground_y`, `ground_y2` model-space heights: a foot closer to the ground than
/// `lock_distance` is planted in world space (via `character_world`) until its target drifts that
/// far horizontally, then released over 1 / `unlock_speed` seconds. The pelvis is lowered when a
/// grounded target is out of reach. The right leg is skipped for invalid indices.
MOSAIC_ANIMATION_API void
SolveFootIK(const assets::SkeletonAsset &skel, Pose &pose, u32 a, u32 b, u32 c, u32 a2, u32 b2,
            u32 c2, glm::vec3 target, glm::vec3 target2, glm::vec3 pole, f32 weight, f32 ground_y,
            f32 ground_y2, f32 lock_distance, f32 unlock_speed, FootIKRunState &state, f32 dt,
            const glm::mat4 &character_world = glm::mat4(1.0f), IkWorkspace *workspace = nullptr);

} // namespace mosaic::animation
