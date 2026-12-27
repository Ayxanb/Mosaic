#include <mosaic/animation/inertialization.hpp>

#include <algorithm>
#include <cmath>

namespace mosaic::animation {

f32 InertializeScalar(f32 x0, f32 v0, f32 t, f32 duration) {
  if (duration <= 1e-6f)
    return 0.0f;
  if (t >= duration)
    return 0.0f;
  const f32 T = duration;
  const f32 c2 = -(2.0f * v0 * T + 3.0f * x0) / (T * T);
  const f32 c3 = (v0 * T + 2.0f * x0) / (T * T * T);
  return c3 * t * t * t + c2 * t * t + v0 * t + x0;
}

glm::vec3 QuatToRotVec(glm::quat q) {
  if (q.w < 0.0f)
    q = -q; /* shortest arc */
  const f32 s = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z);
  if (s < 1e-6f)
    return glm::vec3(2.0f * q.x, 2.0f * q.y, 2.0f * q.z); /* small-angle */
  const f32 angle = 2.0f * std::atan2(s, q.w);
  return glm::vec3(q.x, q.y, q.z) * (angle / s);
}

glm::quat RotVecToQuat(glm::vec3 v) {
  const f32 angle = glm::length(v);
  if (angle < 1e-6f)
    return glm::normalize(glm::quat(1.0f, 0.5f * v.x, 0.5f * v.y, 0.5f * v.z));
  const glm::vec3 axis = v / angle;
  const f32 h = angle * 0.5f;
  const f32 sn = std::sin(h);
  return glm::quat(std::cos(h), axis.x * sn, axis.y * sn, axis.z * sn);
}

void Inertializer::Reset(u32 jc) {
  t0_.assign(jc, glm::vec3(0.0f));
  tv_.assign(jc, glm::vec3(0.0f));
  s0_.assign(jc, glm::vec3(0.0f));
  sv_.assign(jc, glm::vec3(0.0f));
  r0_.assign(jc, glm::vec3(0.0f));
  rv_.assign(jc, glm::vec3(0.0f));
  duration_ = elapsed_ = 0.0f;
  active_ = false;
}

void Inertializer::Begin(const Pose &prev, const Pose &prev2, f32 dt_prev, const Pose &target,
                         f32 duration) {
  const u32 jc = std::min({prev.Size(), prev2.Size(), target.Size()});
  Reset(jc);
  const f32 inv_dt = dt_prev > 1e-6f ? 1.0f / dt_prev : 0.0f;
  for (u32 j = 0; j < jc; ++j) {
    t0_[j] = prev[j].t - target[j].t;
    tv_[j] = (prev[j].t - prev2[j].t) * inv_dt;
    s0_[j] = prev[j].s - target[j].s;
    sv_[j] = (prev[j].s - prev2[j].s) * inv_dt;
    r0_[j] = QuatToRotVec(glm::normalize(prev[j].r * glm::inverse(target[j].r)));
    rv_[j] = QuatToRotVec(glm::normalize(prev[j].r * glm::inverse(prev2[j].r))) * inv_dt;
  }
  duration_ = duration;
  elapsed_ = 0.0f;
  active_ = duration > 1e-6f && jc > 0;
}

void Inertializer::Apply(const Pose &target, f32 dt, Pose &out) {
  if (!active_) {
    out = target;
    return;
  }
  elapsed_ += dt;
  if (elapsed_ >= duration_) {
    active_ = false;
    out = target;
    return;
  }

  const u32 jc = std::min<u32>(target.Size(), static_cast<u32>(t0_.size()));
  out = target;
  /* Hoist cubic Hermite basis weights h00(u) and T * h10(u) out of the
     per-bone loop so each joint only performs vector multiply-adds. */
  const f32 u = elapsed_ / duration_;
  const f32 u2 = u * u;
  const f32 u3 = u2 * u;
  const f32 h00 = 2.0f * u3 - 3.0f * u2 + 1.0f;
  const f32 h10 = (u3 - 2.0f * u2 + u) * duration_;
  for (u32 j = 0; j < jc; ++j) {
    out[j].t = target[j].t + (t0_[j] * h00 + tv_[j] * h10);
    out[j].s = target[j].s + (s0_[j] * h00 + sv_[j] * h10);
    out[j].r = glm::normalize(RotVecToQuat(r0_[j] * h00 + rv_[j] * h10) * target[j].r);
  }
}

} /* namespace mosaic::animation */
