#include <mosaic/animation/pose.hpp>

#include <algorithm>
#include <cmath>

namespace mosaic::animation {

namespace {

/* SIMD-friendly normalized linear interpolation with shortest-arc hemisphere
   alignment (avoids per-joint trig calls in slerp). */
MOSAIC_INLINE glm::quat Nlerp(const glm::quat &a, const glm::quat &b, f32 w) noexcept {
  const f32 d = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
  const glm::quat b_aligned = (d < 0.0f) ? -b : b;
  const glm::quat q = a + (b_aligned - a) * w;
  const f32 len_sq = q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w;
  return len_sq > 1e-12f ? q * (1.0f / std::sqrt(len_sq)) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
}

} /* namespace */

glm::mat4 Compose(const JointTransform &j) {
  glm::mat4 m = glm::mat4_cast(j.r);
  m[0] *= j.s.x;
  m[1] *= j.s.y;
  m[2] *= j.s.z;
  m[3] = glm::vec4(j.t, 1.0f);
  return m;
}

void Blend(Pose &out, const Pose &a, const Pose &b, f32 w) {
  if (a.Size() != b.Size() || !std::isfinite(w) || w <= 1e-6f) {
    if (&out != &a)
      out = a;
    return;
  }
  if (w >= 1.0f - 1e-6f) {
    if (&out != &b)
      out = b;
    return;
  }
  const u32 n = a.Size();
  out.Resize(n);
  for (u32 i = 0; i < n; ++i) {
    out[i].t = glm::mix(a[i].t, b[i].t, w);
    out[i].r = Nlerp(a[i].r, b[i].r, w);
    out[i].s = glm::mix(a[i].s, b[i].s, w);
  }
}

void BlendMasked(Pose &out, const Pose &base, const Pose &overlay, f32 w,
                 const std::vector<f32> *mask) {
  if (base.Size() != overlay.Size() || !std::isfinite(w) || w <= 1e-6f) {
    if (&out != &base)
      out = base;
    return;
  }
  const u32 n = base.Size();
  out.Resize(n);
  for (u32 i = 0; i < n; ++i) {
    const f32 wj = (mask && i < mask->size()) ? w * (*mask)[i] : w;
    if (wj <= 1e-6f) {
      if (&out != &base)
        out[i] = base[i];
      continue;
    }
    if (wj >= 1.0f - 1e-6f) {
      out[i] = overlay[i];
      continue;
    }
    out[i].t = glm::mix(base[i].t, overlay[i].t, wj);
    out[i].r = Nlerp(base[i].r, overlay[i].r, wj);
    out[i].s = glm::mix(base[i].s, overlay[i].s, wj);
  }
}

void MakeAdditive(Pose &delta, const Pose &pose, const Pose &ref) {
  const u32 n = pose.Size();
  delta.Resize(n);
  for (u32 i = 0; i < n; ++i) {
    delta[i].t = pose[i].t - (i < ref.Size() ? ref[i].t : glm::vec3(0.0f));
    delta[i].s = pose[i].s - (i < ref.Size() ? ref[i].s : glm::vec3(1.0f));
    delta[i].r = glm::inverse(i < ref.Size() ? ref[i].r : glm::quat(1, 0, 0, 0)) * pose[i].r;
  }
}

void ApplyAdditive(Pose &out, const Pose &base, const Pose &delta, f32 w,
                   const std::vector<f32> *mask) {
  if (!std::isfinite(w) || w <= 1e-6f || delta.Empty()) {
    if (&out != &base)
      out = base;
    return;
  }
  const u32 n = base.Size();
  out.Resize(n);
  const glm::quat id(1.0f, 0.0f, 0.0f, 0.0f);
  for (u32 i = 0; i < n; ++i) {
    const f32 wj = (mask && i < mask->size()) ? w * (*mask)[i] : w;
    if (wj <= 1e-6f || i >= delta.Size()) {
      if (&out != &base)
        out[i] = base[i];
      continue;
    }
    out[i].t = base[i].t + delta[i].t * wj;
    out[i].s = base[i].s + delta[i].s * wj;
    out[i].r = glm::normalize(base[i].r * Nlerp(id, delta[i].r, wj));
  }
}

void PoseAccumulator::Reset(u32 n) {
  pos_.assign(n, glm::vec3(0.0f));
  scl_.assign(n, glm::vec3(0.0f));
  rot_.assign(n, glm::quat(0.0f, 0.0f, 0.0f, 0.0f));
  total_ = 0.0f;
}

void PoseAccumulator::Add(const Pose &p, f32 weight) {
  if (weight <= 0.0f)
    return;
  const u32 n = std::min<u32>(p.Size(), static_cast<u32>(pos_.size()));
  for (u32 j = 0; j < n; ++j) {
    pos_[j] += p[j].t * weight;
    scl_[j] += p[j].s * weight;
    glm::quat q = p[j].r;
    const glm::quat &acc = rot_[j];
    /* Neighbourhood: flip into the accumulator's hemisphere so the sum doesn't
     * cancel. */
    if (acc.x * q.x + acc.y * q.y + acc.z * q.z + acc.w * q.w < 0.0f)
      q = -q;
    rot_[j] += q * weight;
  }
  total_ += weight;
}

void PoseAccumulator::Finalize(Pose &out) const {
  if (total_ <= 1e-6f)
    return;
  const u32 n = static_cast<u32>(pos_.size());
  out.Resize(n);
  const f32 inv = 1.0f / total_;
  for (u32 j = 0; j < n; ++j) {
    out[j].t = pos_[j] * inv;
    out[j].s = scl_[j] * inv;
    const glm::quat &r = rot_[j];
    const f32 len = std::sqrt(r.x * r.x + r.y * r.y + r.z * r.z + r.w * r.w);
    out[j].r = len > 1e-6f ? r * (1.0f / len) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
  }
}

} /* namespace mosaic::animation */
