#include <mosaic/animation/root_motion.hpp>

#include <mosaic/animation/clip_sampling.hpp>

namespace mosaic::animation {

u32 FindRootJoint(const assets::SkeletonAsset &skel) {
  for (u32 j = 0; j < skel.JointCount(); ++j)
    if (skel.parent_indices[j] < 0)
      return j;
  return U32_MAX;
}

namespace {

RootMotionDelta Segment(const assets::SkeletonAsset &skel, const assets::AnimationClip &clip,
                        u32 root, f32 a, f32 b) {
  glm::vec3 pa, pb;
  glm::quat ra, rb;
  SampleJoint(skel, clip, root, a, pa, ra);
  SampleJoint(skel, clip, root, b, pb, rb);
  glm::quat dq = glm::normalize(rb * glm::inverse(ra));
  if (dq.w < 0.0f)
    dq = -dq;
  return {pb - pa, dq};
}

} /* namespace */

RootMotionDelta ExtractRootMotion(const assets::SkeletonAsset &skel,
                                  const assets::AnimationClip &clip, u32 root_joint, f32 from_t,
                                  f32 to_t) {
  if (root_joint >= skel.JointCount())
    return {};

  if (to_t >= from_t)
    return Segment(skel, clip, root_joint, from_t, to_t);

  /* Wrapped at the loop boundary: from_t -> end, then start -> to_t. */
  const RootMotionDelta a = Segment(skel, clip, root_joint, from_t, clip.duration);
  const RootMotionDelta b = Segment(skel, clip, root_joint, 0.0f, to_t);
  glm::quat dq = glm::normalize(b.rotation * a.rotation);
  if (dq.w < 0.0f)
    dq = -dq;
  return {a.translation + b.translation, dq};
}

} /* namespace mosaic::animation */
