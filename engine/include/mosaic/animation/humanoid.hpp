#pragma once

// Finds the parts of a body in a skeleton by its joint names, so that foot
// placement and ragdolls work on common rigs without a list of joints.

#include <mosaic/assets/skeleton.hpp>
#include <mosaic/base/defines.hpp>

#include <string_view>

namespace mosaic::animation {

enum class BodyPart : u8 {
  None, ///< Fingers, toes, twist and helper joints, and names that say nothing.
  Pelvis,
  Spine,
  Neck,
  Head,
  Shoulder, ///< Collar bone.
  UpperArm,
  LowerArm,
  Hand,
  UpperLeg,
  LowerLeg,
  Foot,
};

/// Reads the part from a joint name as Mixamo, Unreal, VRM and Rigify rigs write them, ignoring
/// case, separators and prefixes.
[[nodiscard]] MOSAIC_ANIMATION_API BodyPart ClassifyJoint(std::string_view name);

/// Joints of one leg; U32_MAX where there is none.
struct LegJoints {
  u32 hip = U32_MAX;
  u32 knee = U32_MAX;
  u32 foot = U32_MAX;

  [[nodiscard]] bool IsValid() const noexcept {
    return hip != U32_MAX && knee != U32_MAX && foot != U32_MAX;
  }
};

/// The first two joints that ClassifyJoint calls a foot and that have a knee and a hip above them.
/// Returns how many legs were found.
MOSAIC_ANIMATION_API u32 FindLegs(const assets::SkeletonAsset &skeleton, LegJoints (&legs)[2]);

} // namespace mosaic::animation
