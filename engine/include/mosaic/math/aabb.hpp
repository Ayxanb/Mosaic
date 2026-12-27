#pragma once

#include <mosaic/base/defines.hpp>
#include <mosaic/math/math.hpp>

namespace mosaic::world {

/// Axis-aligned bounding box. A default-constructed box is empty (inverted) until expanded. Stored
/// in local space on MeshComponent.
struct AABB {
  glm::vec3 min = glm::vec3(F32_MAX);
  glm::vec3 max = glm::vec3(F32_MIN);

  /// Transform using Jim Arvo's method (18 muls, 18 adds) - handles rotation, shear, and
  /// non-uniform or negative scale without transforming all 8 corners.
  [[nodiscard]] AABB Transform(const glm::mat4 &m) const noexcept {
    if (!IsValid())
      return *this;
    glm::vec3 new_min(m[3]);
    glm::vec3 new_max = new_min;
    for (int j = 0; j < 3; ++j) {
      const glm::vec3 col(m[j]);
      const glm::vec3 a = col * min[j];
      const glm::vec3 b = col * max[j];
      new_min += glm::min(a, b);
      new_max += glm::max(a, b);
    }
    return AABB{.min = new_min, .max = new_max};
  }

  MOSAIC_INLINE void Expand(const glm::vec3 &p) noexcept {
    min = glm::min(min, p);
    max = glm::max(max, p);
  }

  MOSAIC_INLINE void Expand(const AABB &other) noexcept {
    Expand(other.min);
    Expand(other.max);
  }

  [[nodiscard]] MOSAIC_INLINE bool IsValid() const noexcept {
    return min.x <= max.x && min.y <= max.y && min.z <= max.z;
  }
  [[nodiscard]] MOSAIC_INLINE glm::vec3 Center() const noexcept { return (min + max) * 0.5f; }
  [[nodiscard]] MOSAIC_INLINE glm::vec3 Extents() const noexcept { return (max - min) * 0.5f; }
  [[nodiscard]] MOSAIC_INLINE f32 Radius() const noexcept { return glm::length(Extents()); }

  [[nodiscard]] MOSAIC_INLINE bool Intersects(const AABB &o) const noexcept {
    return (min.x <= o.max.x && max.x >= o.min.x) && (min.y <= o.max.y && max.y >= o.min.y) &&
           (min.z <= o.max.z && max.z >= o.min.z);
  }

  [[nodiscard]] MOSAIC_INLINE bool Contains(const glm::vec3 &p) const noexcept {
    return (p.x >= min.x && p.x <= max.x) && (p.y >= min.y && p.y <= max.y) &&
           (p.z >= min.z && p.z <= max.z);
  }
};

} // namespace mosaic::world
