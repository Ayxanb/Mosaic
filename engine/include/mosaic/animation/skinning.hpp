#pragma once

// Skinning backend - the single place a local-space Pose becomes the CPU bone
// palette. Every pose producer (the graph evaluator and the simple direct
// player) funnels through here, so the model-space hierarchy math lives in
// exactly one spot. The GPU upload of the palette lives in
// anim_gfx::GpuSkinnedMesh, keeping animation device-free.

#include <mosaic/animation/pose.hpp>
#include <mosaic/assets/skeleton.hpp>
#include <mosaic/base/error.hpp>

#include <glm/glm.hpp>
#include <string_view>
#include <vector>

namespace mosaic::animation {

/// Build the skinning palette from a local-space pose: compose locals (prepending the skeleton's
/// node_prefix), accumulate world matrices parent-before-child, then palette[j] = global_inverse *
/// world[j] * inverse_bind[j]. Resizes out_palette to the joint count; joints missing from the pose
/// use identity. A skeleton with too few parents or bind matrices, or with a child stored before
/// its parent, leaves it empty.
MOSAIC_ANIMATION_API void BuildSkinningPalette(const assets::SkeletonAsset &skel,
                                               const Pose &local_pose,
                                               std::vector<glm::mat4> &out_palette);

/// Model-space transform of a socket, offset being relative to the named joint, evaluated from a
/// fully blended local pose. InvalidArgument for an unknown joint, a pose that does not match the
/// skeleton, or invalid ancestry.
[[nodiscard]] MOSAIC_ANIMATION_API Result<glm::mat4>
EvaluateBoneSocket(const assets::SkeletonAsset &skeleton, const Pose &pose, std::string_view joint,
                   const JointTransform &offset = {});

} // namespace mosaic::animation
