#pragma once

// Pose - the currency of the animation system. A Pose is one local-space TRS
// per skeleton joint; blend / additive / mask / inertialize all operate on
// these TRS streams, and we compose to matrices exactly once, at skinning time
// (see animation/skinning.hpp). Keeping everything in local-space TRS is what
// makes N-way blending and layering cheap and exact.

#include <mosaic/base/defines.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <vector>

namespace mosaic::animation {

/// Local-space transform of a single joint.
struct JointTransform {
  glm::vec3 t{0.0f};                   // translation
  glm::quat r{1.0f, 0.0f, 0.0f, 0.0f}; // rotation
  glm::vec3 s{1.0f};                   // scale
};

/// Local-space transforms indexed by joint. Indexing is unchecked.
struct Pose {
  std::vector<JointTransform> joints;

  u32 Size() const noexcept { return static_cast<u32>(joints.size()); }
  bool Empty() const noexcept { return joints.empty(); }
  void Resize(u32 n) { joints.resize(n); }

  JointTransform &operator[](u32 i) { return joints[i]; }
  const JointTransform &operator[](u32 i) const { return joints[i]; }
};

/// Compose a joint's local TRS into a 4x4 matrix (scale the rotation columns, set translation).
MOSAIC_ANIMATION_API glm::mat4 Compose(const JointTransform &j);

/// Per-joint mix of translation and scale with rotation nlerp. Copies `a` when the sizes differ or
/// `w` is about 0, and `b` when it is about 1. `out` may alias either input.
MOSAIC_ANIMATION_API void Blend(Pose &out, const Pose &a, const Pose &b, f32 w);

/// Blend with a per-joint weight w * mask[j]; a null mask or a joint past its end uses `w`. Copies
/// `base` when the sizes differ. `out` may alias `base`.
MOSAIC_ANIMATION_API void BlendMasked(Pose &out, const Pose &base, const Pose &overlay, f32 w,
                                      const std::vector<f32> *mask);

/// delta = pose 'minus' ref: translation and scale differences, and rotation inverse(ref.r) *
/// pose.r. ApplyAdditive composes it as base.r * delta.r, so base == ref gives back pose.
MOSAIC_ANIMATION_API void MakeAdditive(Pose &delta, const Pose &pose, const Pose &ref);

/// out[j] = base[j] (+) delta[j] * (w * mask[j]): adds a (fraction of a) delta from MakeAdditive
/// onto `base`. `mask` may be null. `out` may alias `base`.
MOSAIC_ANIMATION_API void ApplyAdditive(Pose &out, const Pose &base, const Pose &delta, f32 w,
                                        const std::vector<f32> *mask);

/// Weighted N-pose blend (nlerp-of-many): translation/scale are weighted means, rotations are
/// neighbourhooded weighted-quaternion sums then renormalized. Reset -> Add each contributor ->
/// Finalize. Reused by blend trees, layers, and the graph evaluator.
class MOSAIC_ANIMATION_API PoseAccumulator {
public:
  void Reset(u32 joint_count);
  void Add(const Pose &p, f32 weight);
  /// Write the normalized blend into `out` (resized to joint_count). When the summed weight is ~0
  /// it leaves `out` untouched, so callers pre-fill a fallback (bind) pose.
  void Finalize(Pose &out) const;

  f32 Total() const noexcept { return total_; }

private:
  std::vector<glm::vec3> pos_;
  std::vector<glm::vec3> scl_;
  std::vector<glm::quat> rot_;
  f32 total_ = 0.0f;
};

} // namespace mosaic::animation
