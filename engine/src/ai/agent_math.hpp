#pragma once

// Input guards and grid math shared by the crowd and avoidance code.

#include <algorithm>
#include <cmath>

#include <glm/glm.hpp>

#include <mosaic/base/defines.hpp>

namespace mosaic::ai {

[[nodiscard]] inline bool IsFiniteVec3(const glm::vec3 &v) noexcept {
  return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

/// `v` with each non-finite component replaced by zero.
[[nodiscard]] inline glm::vec3 SanitizeVec3(const glm::vec3 &v) noexcept {
  return glm::vec3(std::isfinite(v.x) ? v.x : 0.0f, std::isfinite(v.y) ? v.y : 0.0f,
                   std::isfinite(v.z) ? v.z : 0.0f);
}

/// `fallback` when `v` is not finite, otherwise `v` clamped to zero or more.
[[nodiscard]] inline f32 SanitizeNonNeg(f32 v, f32 fallback) noexcept {
  if (!std::isfinite(v))
    return fallback;
  return v > 0.0f ? v : 0.0f;
}

/// Grid cell of a coordinate, clamped to +-1e9 cells. Zero when not finite.
[[nodiscard]] inline i32 QuantizeCell(f32 coord, f32 inv_cell_size) noexcept {
  const f64 scaled = static_cast<f64>(coord) * static_cast<f64>(inv_cell_size);
  if (!std::isfinite(scaled))
    return 0;
  constexpr f64 kMaxCell = 1.0e9;
  const f64 clamped = std::clamp(std::floor(scaled), -kMaxCell, kMaxCell);
  return static_cast<i32>(clamped);
}

} // namespace mosaic::ai
