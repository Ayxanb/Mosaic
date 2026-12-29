#pragma once

// Types and callback conventions shared by every spatial structure.
//
// All structures expose the same queries with the same parameter order: shape,
// then callback, then any structure-specific options.
//
// QueryAabb(box, callback)
// QuerySphere(center, radius, callback)
// QueryFrustum(planes, callback)
// QueryRay(origin, direction, max_distance, callback)
// QueryRayClosest(origin, direction, max_distance) -> std::optional<RayHit>
// QueryNearest(point, max_distance)               -> std::optional<NearestHit>
// Bounds(id) -> std::optional<Aabb>
// Count()    -> std::size_t
//
// Every matching id is reported exactly once, in unspecified order.
// Overlap callbacks are void(u64 id), or bool(u64 id) where false stops the
// query. Ray callbacks take (u64 id, f32 distance) and return void, bool (false
// stops) or f32, the new maximum distance (<= 0 stops). Frustum planes are
// glm::vec4(n, d) with dot(n, p) + d >= 0 inside. Callbacks must not modify the
// structure being queried.

#include <algorithm>
#include <cmath>
#include <span>
#include <type_traits>
#include <utility>

#include <mosaic/base/defines.hpp>
#include <mosaic/math/aabb.hpp>
#include <mosaic/math/math.hpp>

namespace mosaic::spatial {

using Aabb = world::AABB;

struct RayHit {
  u64 id = 0u;
  /// World units along the normalized ray to the entry point of the AABB.
  f32 distance = 0.0f;
};

struct NearestHit {
  u64 id = 0u;
  f32 distance_sq = F32_MAX;
};

namespace detail {

template <typename Callback> [[nodiscard]] MOSAIC_INLINE bool Visit(Callback &cb, u64 id) {
  using Ret = std::invoke_result_t<Callback &, u64>;
  if constexpr (std::is_convertible_v<Ret, bool>) {
    return static_cast<bool>(cb(id));
  } else {
    cb(id);
    return true;
  }
}

/// Returns false when the query must stop; an f32 callback may shrink `max_distance`.
template <typename Callback>
[[nodiscard]] MOSAIC_INLINE bool VisitRay(Callback &cb, u64 id, f32 distance, f32 &max_distance) {
  using Ret = std::invoke_result_t<Callback &, u64, f32>;
  if constexpr (std::is_same_v<Ret, bool>) {
    return cb(id, distance);
  } else if constexpr (std::is_floating_point_v<Ret>) {
    const f32 next = static_cast<f32>(cb(id, distance));
    if (std::isnan(next) || next <= 0.0f)
      return false;
    if (next < max_distance)
      max_distance = next;
    return true;
  } else {
    cb(id, distance);
    return true;
  }
}

/// True when all 6 frustum planes have finite components.
[[nodiscard]] MOSAIC_INLINE bool
FrustumPlanesFinite(std::span<const glm::vec4, 6> planes) noexcept {
  for (const glm::vec4 &plane : planes) {
    if (!std::isfinite(plane.x) || !std::isfinite(plane.y) || !std::isfinite(plane.z) ||
        !std::isfinite(plane.w))
      return false;
  }
  return true;
}

/// True unless the box lies entirely behind one of the planes (or any plane test is non-finite).
[[nodiscard]] MOSAIC_INLINE bool AabbTouchesFrustum(const Aabb &box,
                                                    std::span<const glm::vec4, 6> planes) noexcept {
  for (const glm::vec4 &plane : planes) {
    const glm::vec3 p_vertex{
        plane.x >= 0.0f ? box.max.x : box.min.x,
        plane.y >= 0.0f ? box.max.y : box.min.y,
        plane.z >= 0.0f ? box.max.z : box.min.z,
    };
    if (!(plane.x * p_vertex.x + plane.y * p_vertex.y + plane.z * p_vertex.z + plane.w >= 0.0f))
      return false;
  }
  return true;
}

/// Reciprocal ray direction, 0 on an axis the ray runs parallel to.
[[nodiscard]] MOSAIC_INLINE glm::vec3 InverseDirection(const glm::vec3 &unit_dir) noexcept {
  const auto reciprocal = [](f32 d) noexcept { return std::abs(d) > 1e-8f ? 1.0f / d : 0.0f; };
  return {reciprocal(unit_dir.x), reciprocal(unit_dir.y), reciprocal(unit_dir.z)};
}

/// Slab test of a ray against a box within max_dist; out_t_min is the entry distance. inv_dir
/// comes from InverseDirection.
[[nodiscard]] MOSAIC_INLINE bool RayIntersectsAabb(const glm::vec3 &origin,
                                                   const glm::vec3 &inv_dir, f32 max_dist,
                                                   const Aabb &box, f32 &out_t_min) noexcept {
  f32 tmin = 0.0f;
  f32 tmax = max_dist;
  for (int a = 0; a < 3; ++a) {
    const f32 inv_d = inv_dir[a];
    if (inv_d == 0.0f) {
      if (origin[a] < box.min[a] || origin[a] > box.max[a])
        return false;
    } else {
      f32 t0 = (box.min[a] - origin[a]) * inv_d;
      f32 t1 = (box.max[a] - origin[a]) * inv_d;
      if (t0 > t1)
        std::swap(t0, t1);
      tmin = std::max(tmin, t0);
      tmax = std::min(tmax, t1);
      if (tmin > tmax)
        return false;
    }
  }
  out_t_min = tmin;
  return true;
}

} // namespace detail

} // namespace mosaic::spatial
