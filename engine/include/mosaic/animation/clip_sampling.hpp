#pragma once

// Clip sampling - turn a keyframed AnimationClip + a skeleton into a
// local-space Pose, plus the loop/clamp cursor advance. Pure (skeleton + clip
// in, Pose out); no ECS or GPU.

#include <mosaic/animation/pose.hpp>
#include <mosaic/assets/skeleton.hpp>

namespace mosaic::animation {

/// Fill `out` with each joint's bind-pose TRS, decomposed from the skeleton's local bind matrices
/// (column lengths = scale, de-scaled basis = rotation; valid for shear-free TRS).
MOSAIC_ANIMATION_API void FillBindPose(const assets::SkeletonAsset &skel, Pose &out);

/// Sample one clip at time `t` (seconds) into a local-space pose; bind-pose fallback for every
/// joint/stream the clip does not animate. `out` is resized to the skeleton's joint count.
MOSAIC_ANIMATION_API void SampleClip(const assets::SkeletonAsset &skel,
                                     const assets::AnimationClip &clip, f32 t, Pose &out);

/// Sample a single joint's translation + rotation at time `t` (bind pose for streams the clip does
/// not animate). Root-motion extraction uses this so it doesn't pose the entire skeleton just to
/// read one joint.
MOSAIC_ANIMATION_API void SampleJoint(const assets::SkeletonAsset &skel,
                                      const assets::AnimationClip &clip, u32 joint, f32 t,
                                      glm::vec3 &out_pos, glm::quat &out_rot);

/// Advances a cursor in seconds, wrapping when looping and clamping otherwise. Returns 0 for a
/// non-finite time or a clip without duration.
MOSAIC_ANIMATION_API f32 AdvanceClipTime(f32 t, f32 dt_scaled, const assets::AnimationClip &clip,
                                         bool loop);

} // namespace mosaic::animation
