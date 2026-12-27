#pragma once

// Root motion - locomotion baked into the root joint, extracted as a full
// translation + rotation delta between two clip playback times (loop-aware)
// so RootMotionSystem can drive the entity Transform without mesh sliding.

#include <mosaic/assets/skeleton.hpp>
#include <mosaic/base/defines.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

namespace mosaic::animation {

/// Change of the root joint's local transform between two times.
struct RootMotionDelta {
  glm::vec3 translation{0.0f};
  glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
};

/// Index of the first root joint (parent_indices[j] < 0), or U32_MAX if none.
MOSAIC_ANIMATION_API u32 FindRootJoint(const assets::SkeletonAsset &skel);

/// Root delta from `from_t` to `to_t` seconds. to_t < from_t is taken as one loop wrap, so it does
/// not describe reverse playback. Zero for a bad joint index.
MOSAIC_ANIMATION_API RootMotionDelta ExtractRootMotion(const assets::SkeletonAsset &skel,
                                                       const assets::AnimationClip &clip,
                                                       u32 root_joint, f32 from_t, f32 to_t);

} // namespace mosaic::animation
