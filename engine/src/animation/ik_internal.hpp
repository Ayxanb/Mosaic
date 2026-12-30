#pragma once

/* Steps that the IK solvers and foot placement share. Src-local on purpose. "Model" is the space in
   which the solvers work: the joint chain without SkeletonAsset::global_inverse. */

#include <mosaic/animation/ik.hpp>
#include <mosaic/animation/pose.hpp>
#include <mosaic/assets/skeleton.hpp>

#include <vector>

namespace mosaic::animation::detail {

/* Refreshes the model-space transforms of `joint` and all of its ancestors, in O(depth). */
void ComputeJointWithAncestors(const assets::SkeletonAsset &skel, const Pose &pose, IkWorkspace &ws,
                               u32 joint);

/* Turns joint `j` by a model-space rotation and writes the local rotation that does it. The joint
   and its parent must be up to date in `model`. */
void RotateJointWorld(const assets::SkeletonAsset &skel, const std::vector<glm::mat4> &model,
                      Pose &pose, u32 j, glm::quat world_rot);

/* Moves joint `j` by a model-space offset. Its parent must be up to date in `model`. */
void MoveJoint(const assets::SkeletonAsset &skel, const std::vector<glm::mat4> &model, Pose &pose,
               u32 j, const glm::vec3 &delta_model);

/* Lowest common ancestor of the thigh joints a and a2, the parent of a for a single leg, or 0. */
u32 FindPelvisJoint(const assets::SkeletonAsset &skel, u32 a, u32 a2);

} /* namespace mosaic::animation::detail */
