#include "modules/editor_shell/spring.hpp"

#include <cmath>

namespace mosaic::editor {

namespace {

// Closer and slower than this, in units of the value and per second, the spring is at rest.
constexpr f32 kRestDistance = 0.001f;
constexpr f32 kRestSpeed = 0.01f;

} // namespace

void Spring::Update(f32 target, f32 delta_seconds) noexcept {
  if (!(delta_seconds > 0.0f))
    return;
  // The exact solution of x'' = -stiffness x - damping x', so the step size does not matter.
  const f32 x = value - target;
  const f32 v = velocity;
  const f32 half = damping * 0.5f;
  const f32 discriminant = half * half - stiffness;
  const f32 t = delta_seconds;
  f32 next_x = 0.0f;
  f32 next_v = 0.0f;
  if (discriminant < 0.0f) {
    const f32 omega = std::sqrt(-discriminant);
    const f32 b = (v + half * x) / omega;
    const f32 decay = std::exp(-half * t);
    const f32 c = std::cos(omega * t);
    const f32 s = std::sin(omega * t);
    next_x = decay * (x * c + b * s);
    next_v = decay * ((b * omega - half * x) * c - (x * omega + half * b) * s);
  } else if (discriminant > 0.0f) {
    const f32 root = std::sqrt(discriminant);
    const f32 r1 = -half + root;
    const f32 r2 = -half - root;
    const f32 c1 = (v - r2 * x) / (r1 - r2);
    const f32 c2 = x - c1;
    const f32 e1 = std::exp(r1 * t);
    const f32 e2 = std::exp(r2 * t);
    next_x = c1 * e1 + c2 * e2;
    next_v = c1 * r1 * e1 + c2 * r2 * e2;
  } else {
    const f32 b = v + half * x;
    const f32 decay = std::exp(-half * t);
    next_x = (x + b * t) * decay;
    next_v = (v - half * b * t) * decay;
  }
  if (std::abs(next_x) < kRestDistance && std::abs(next_v) < kRestSpeed) {
    value = target;
    velocity = 0.0f;
  } else {
    value = target + next_x;
    velocity = next_v;
  }
}

} // namespace mosaic::editor
