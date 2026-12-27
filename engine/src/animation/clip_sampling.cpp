#include <mosaic/animation/clip_sampling.hpp>

#include <algorithm>
#include <cmath>
#include <type_traits>

#include <glm/gtc/quaternion.hpp>

namespace mosaic::animation {

namespace {

/* SIMD-friendly normalized linear interpolation with shortest-arc hemisphere
   alignment (avoids per-keyframe trig calls in slerp). */
MOSAIC_INLINE glm::quat Nlerp(const glm::quat &a, const glm::quat &b, f32 w) noexcept {
  const f32 d = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
  const glm::quat b_aligned = (d < 0.0f) ? -b : b;
  const glm::quat q = a + (b_aligned - a) * w;
  const f32 len_sq = q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w;
  return len_sq > 1e-12f ? q * (1.0f / std::sqrt(len_sq)) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
}

/* Binary search for the two keys bracketing `t` in a sorted times array. O(log
   n) vs the old linear scan - significant for clips with many keyframes (60+).
   Safe when values.size() != times.size(): clamps hi to values.size()-1. */
template <typename T>
T SampleTrack(const std::vector<f32> &times, const std::vector<T> &values, f32 t) {
  if (values.empty())
    return T{};
  if (values.size() == 1 || times.empty() || t <= times.front())
    return values.front();
  if (t >= times.back())
    return values.back();

  auto it = std::lower_bound(times.begin(), times.end(), t);
  u32 hi = static_cast<u32>(std::distance(times.begin(), it));
  if (hi == 0)
    return values.front();
  const u32 lo = hi - 1;
  const u32 lo_s = std::min(lo, static_cast<u32>(values.size() - 1));
  const u32 hi_s = std::min(hi, static_cast<u32>(values.size() - 1));
  if (lo_s == hi_s)
    return values[lo_s];

  const f32 range = times[hi] - times[lo];
  const f32 alpha = (range > 1e-6f) ? (t - times[lo]) / range : 0.0f;
  if (alpha <= 1e-6f)
    return values[lo_s];
  if (alpha >= 1.0f - 1e-6f)
    return values[hi_s];

  if constexpr (std::is_same_v<T, glm::quat>)
    return Nlerp(values[lo_s], values[hi_s], alpha);
  else
    return glm::mix(values[lo_s], values[hi_s], alpha);
}

} /* namespace */

void FillBindPose(const assets::SkeletonAsset &skel, Pose &out) {
  const auto &cache = skel.EnsureBindTrsCache();
  const u32 jc = static_cast<u32>(cache.size());
  out.Resize(jc);
  for (u32 j = 0; j < jc; ++j) {
    out[j].t = cache[j].t;
    out[j].r = cache[j].r;
    out[j].s = cache[j].s;
  }
}

void SampleClip(const assets::SkeletonAsset &skel, const assets::AnimationClip &clip, f32 t,
                Pose &out) {
  FillBindPose(skel, out);
  const u32 jc = out.Size();
  for (const assets::JointTrack &track : clip.tracks) {
    const u32 j = track.joint_index;
    if (j >= jc || (track.positions.empty() && track.rotations.empty() && track.scales.empty()))
      continue;
    if (!track.positions.empty())
      out[j].t = SampleTrack(track.pos_times, track.positions, t);
    if (!track.rotations.empty())
      out[j].r = SampleTrack(track.rot_times, track.rotations, t);
    if (!track.scales.empty())
      out[j].s = SampleTrack(track.scl_times, track.scales, t);
  }
}

void SampleJoint(const assets::SkeletonAsset &skel, const assets::AnimationClip &clip, u32 joint,
                 f32 t, glm::vec3 &out_pos, glm::quat &out_rot) {
  /* Bind-pose fallback for streams the clip does not animate (matches
   * SampleClip). */
  const auto &cache = skel.EnsureBindTrsCache();
  if (joint < cache.size()) {
    out_pos = cache[joint].t;
    out_rot = cache[joint].r;
  } else {
    out_pos = glm::vec3(0.0f);
    out_rot = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
  }

  for (const assets::JointTrack &track : clip.tracks) {
    if (track.joint_index != joint)
      continue;
    if (!track.positions.empty())
      out_pos = SampleTrack(track.pos_times, track.positions, t);
    if (!track.rotations.empty())
      out_rot = SampleTrack(track.rot_times, track.rotations, t);
    return;
  }
}

f32 AdvanceClipTime(f32 t, f32 dt_scaled, const assets::AnimationClip &clip, bool loop) {
  t += dt_scaled;
  if (!std::isfinite(t) || !(clip.duration > 0))
    return 0;
  if (loop && clip.duration > 1e-6f) {
    const f32 x = std::fmod(t, clip.duration);
    return x < 0 ? x + clip.duration : x;
  }
  return std::clamp(t, 0.0f, clip.duration);
}

} /* namespace mosaic::animation */
