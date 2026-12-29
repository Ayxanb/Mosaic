#pragma once

// Sparse 3D chunked spatial hash index (Rank 2, header-only).
// Supports O(1) tracked insert/update/remove, exact 3D AABB and sphere
// queries, exact frustum tests, bounded Amanatides-Woo 3D grid
// ray-DDA traversal with precomputed inverse ray direction, and a dedicated
// oversized-object list so large AABBs never bloat grid hash buckets. All
// const query methods are safe for concurrent worker readers. Query names,
// parameter order and callback rules are those of query.hpp; hot loops pass a
// per-worker SpatialQueryScratch after the callback to avoid allocating, and a
// scratch must not be shared by nested or concurrent queries.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/hash.hpp>
#include <mosaic/math/aabb.hpp>
#include <mosaic/math/math.hpp>
#include <mosaic/spatial/query.hpp>

namespace mosaic::spatial {

struct SpatialCellCoord {
  i32 x = 0;
  i32 y = 0;
  i32 z = 0;

  constexpr bool operator==(const SpatialCellCoord &) const noexcept = default;
};

struct SpatialCellHash {
  [[nodiscard]] std::size_t operator()(const SpatialCellCoord &c) const noexcept {
    return static_cast<std::size_t>(base::HashGrid3D(c.x, c.y, c.z));
  }
};

struct SpatialHash3DConfig {
  f32 cell_size = 8.0f;
  u32 initial_bucket_count = 256u;
  /// Entries whose cell footprint exceeds this limit are tracked in oversized_slots_ instead of
  /// replicating across thousands of grid cells.
  u32 max_cells_per_entry = 64u;
};

/// Reusable per-worker deduplication scratch for concurrent const queries. Never share a single
/// SpatialQueryScratch instance across threads concurrently.
struct SpatialQueryScratch {
  std::vector<u32> stamps;
  std::vector<NearestHit> nearest_hits;
  std::vector<NearestHit> nearest_heap;
  u32 current_stamp = 0u;

  void BeginQuery(std::size_t slot_count) {
    ++current_stamp;
    if (current_stamp == 0u) {
      std::fill(stamps.begin(), stamps.end(), 0u);
      current_stamp = 1u;
    }
    if (stamps.size() < slot_count)
      stamps.resize(slot_count, 0u);
  }

  /// Returns true on the first visit to `slot` within the current query.
  [[nodiscard]] MOSAIC_INLINE bool MarkVisited(u32 slot) noexcept {
    if (stamps[slot] == current_stamp)
      return false;
    stamps[slot] = current_stamp;
    return true;
  }
};

/// Uniform-grid index keyed by caller ids, with the query set of query.hpp plus a layer mask: an
/// entry is visited when its mask intersects the query's. Mutation needs exclusive access; const
/// queries may run concurrently. Insert ignores non-finite or inverted boxes.
class SpatialHash3D {
public:
  explicit SpatialHash3D(const SpatialHash3DConfig &cfg = {})
      : cell_size_(std::isfinite(cfg.cell_size) && cfg.cell_size > 1e-4f ? cfg.cell_size : 8.0f),
        inv_cell_size_(1.0 / static_cast<f64>(cell_size_)),
        max_cells_per_entry_(cfg.max_cells_per_entry > 0u ? cfg.max_cells_per_entry : 64u) {
    if (cfg.initial_bucket_count > 0u)
      cells_.reserve(cfg.initial_bucket_count);
  }

  [[nodiscard]] MOSAIC_INLINE f32 CellSize() const noexcept { return cell_size_; }

  [[nodiscard]] MOSAIC_INLINE SpatialCellCoord WorldToCell(const glm::vec3 &p) const noexcept {
    auto coordinate = [&](float v) -> i32 {
      if (!std::isfinite(v))
        return 0;
      return static_cast<i32>(std::clamp(std::floor(static_cast<f64>(v) * inv_cell_size_),
                                         -2147483647.0, 2147483646.0));
    };
    return {coordinate(p.x), coordinate(p.y), coordinate(p.z)};
  }

  [[nodiscard]] MOSAIC_INLINE world::AABB CellBounds(const SpatialCellCoord &c) const noexcept {
    const f64 cs = static_cast<f64>(cell_size_);
    const auto clamp_f32 = [](f64 v) noexcept -> f32 {
      constexpr f64 kMax = static_cast<f64>(F32_MAX);
      return static_cast<f32>(std::clamp(v, -kMax, kMax));
    };
    return world::AABB{
        .min = {clamp_f32(static_cast<f64>(c.x) * cs), clamp_f32(static_cast<f64>(c.y) * cs),
                clamp_f32(static_cast<f64>(c.z) * cs)},
        .max = {clamp_f32(static_cast<f64>(c.x + 1) * cs),
                clamp_f32(static_cast<f64>(c.y + 1) * cs),
                clamp_f32(static_cast<f64>(c.z + 1) * cs)},
    };
  }

  void ReserveEntries(std::size_t count) {
    entries_.reserve(count);
    id_to_slot_.reserve(count);
  }

  void Clear() noexcept {
    cells_.clear();
    oversized_slots_.clear();
    entries_.clear();
    id_to_slot_.clear();
    free_slots_.clear();
    live_count_ = 0u;
    bounds_valid_ = false;
    min_active_cell_ = {};
    max_active_cell_ = {};
  }

  /// Insert an entry by 3D AABB. If `id` is already present, updates its bounds. Entries spanning
  /// more than max_cells_per_entry cells (or outside representable grid cell range) are stored in
  /// oversized_slots_ to prevent hash-bucket bloat and cell clamping drift.
  void Insert(u64 id, const world::AABB &raw_bounds, u32 layer_mask = 0xFFFFFFFFu) {
    if (!ValidBounds(raw_bounds))
      return;
    const auto &bounds = raw_bounds;
    if (const auto it = id_to_slot_.find(id); it != id_to_slot_.end()) {
      entries_[it->second].layer_mask = layer_mask;
      UpdateSlot(it->second, bounds);
      return;
    }

    const SpatialCellCoord min_c = WorldToCell(bounds.min);
    const SpatialCellCoord max_c = WorldToCell(bounds.max);
    const bool oversized = !FitsInGrid(bounds) || IsOversized(min_c, max_c);

    u32 slot = 0u;
    if (!free_slots_.empty()) {
      slot = free_slots_.back();
      free_slots_.pop_back();
      entries_[slot] = Entry{id, bounds, min_c, max_c, layer_mask, true, oversized};
    } else {
      slot = static_cast<u32>(entries_.size());
      entries_.push_back(Entry{id, bounds, min_c, max_c, layer_mask, true, oversized});
    }

    id_to_slot_.emplace(id, slot);
    ++live_count_;

    if (oversized) {
      oversized_slots_.push_back(slot);
    } else {
      for (i32 z = min_c.z; z <= max_c.z; ++z)
        for (i32 y = min_c.y; y <= max_c.y; ++y)
          for (i32 x = min_c.x; x <= max_c.x; ++x)
            cells_[SpatialCellCoord{x, y, z}].push_back(slot);
      ExpandActiveBounds(min_c, max_c);
    }
  }

  void Insert(u64 id, const glm::vec3 &center, f32 radius, u32 layer_mask = 0xFFFFFFFFu) {
    if (!Finite(center) || !std::isfinite(radius) || radius < 0.0f)
      return;
    Insert(id, world::AABB{.min = center - glm::vec3(radius), .max = center + glm::vec3(radius)},
           layer_mask);
  }

  bool SetLayerMask(u64 id, u32 layer_mask) noexcept {
    const auto it = id_to_slot_.find(id);
    if (it == id_to_slot_.end())
      return false;
    entries_[it->second].layer_mask = layer_mask;
    return true;
  }

  [[nodiscard]] std::optional<u32> LayerMask(u64 id) const noexcept {
    const auto it = id_to_slot_.find(id);
    if (it == id_to_slot_.end())
      return std::nullopt;
    return entries_[it->second].layer_mask;
  }

  /// Update bounds for an existing id. O(1) zero-hash fast path when the cell footprint is
  /// unchanged; otherwise migrates only exited/entered cells or transitions between grid cells and
  /// oversized_slots_. Returns false if `id` is not present.
  bool Update(u64 id, const world::AABB &raw_bounds) {
    const auto it = id_to_slot_.find(id);
    if (it == id_to_slot_.end())
      return false;
    if (!ValidBounds(raw_bounds))
      return false;
    UpdateSlot(it->second, raw_bounds);
    return true;
  }

  bool Update(u64 id, const glm::vec3 &center, f32 radius) {
    if (!Finite(center) || !std::isfinite(radius) || radius < 0.0f)
      return false;
    return Update(
        id, world::AABB{.min = center - glm::vec3(radius), .max = center + glm::vec3(radius)});
  }

  /// Remove an entry by id (callers do not need to supply historical bounds).
  bool Remove(u64 id) {
    const auto it = id_to_slot_.find(id);
    if (it == id_to_slot_.end())
      return false;

    const u32 slot = it->second;
    Entry &e = entries_[slot];
    if (e.oversized) {
      RemoveSlotFromOversized(slot);
    } else {
      bool boundary_removed = false;
      for (i32 z = e.min_cell.z; z <= e.max_cell.z; ++z)
        for (i32 y = e.min_cell.y; y <= e.max_cell.y; ++y)
          for (i32 x = e.min_cell.x; x <= e.max_cell.x; ++x)
            boundary_removed |= RemoveSlotFromCell(SpatialCellCoord{x, y, z}, slot);
      if (cells_.empty()) {
        bounds_valid_ = false;
        min_active_cell_ = {};
        max_active_cell_ = {};
      } else if (boundary_removed) {
        RecomputeActiveBounds();
      }
    }

    e.alive = false;
    e.oversized = false;
    free_slots_.push_back(slot);
    id_to_slot_.erase(it);
    --live_count_;
    return true;
  }

  [[nodiscard]] bool Contains(u64 id) const noexcept {
    return id_to_slot_.find(id) != id_to_slot_.end();
  }

  [[nodiscard]] std::optional<Aabb> Bounds(u64 id) const noexcept {
    const auto it = id_to_slot_.find(id);
    if (it == id_to_slot_.end())
      return std::nullopt;
    return entries_[it->second].bounds;
  }

  [[nodiscard]] std::size_t Count() const noexcept { return live_count_; }
  [[nodiscard]] bool Empty() const noexcept { return live_count_ == 0u; }
  [[nodiscard]] u32 ActiveCellCount() const noexcept { return static_cast<u32>(cells_.size()); }
  [[nodiscard]] u32 OversizedCount() const noexcept {
    return static_cast<u32>(oversized_slots_.size());
  }
  [[nodiscard]] bool HasActiveBounds() const noexcept { return bounds_valid_; }
  [[nodiscard]] SpatialCellCoord MinActiveCell() const noexcept { return min_active_cell_; }
  [[nodiscard]] SpatialCellCoord MaxActiveCell() const noexcept { return max_active_cell_; }

  template <typename Callback>
  void QueryAabb(const Aabb &box, Callback &&cb, u32 layer_mask = ~0u) const {
    SpatialQueryScratch scratch;
    QueryAabb(box, cb, scratch, layer_mask);
  }

  template <typename Callback>
  void QueryAabb(const Aabb &box, Callback &&cb, SpatialQueryScratch &scratch,
                 u32 layer_mask = ~0u) const {
    if (live_count_ == 0u || layer_mask == 0u || !ValidBounds(box))
      return;
    VisitOverlaps(box, cb, scratch, layer_mask,
                  [&](const Aabb &bounds) noexcept { return bounds.Intersects(box); });
  }

  template <typename Callback>
  void QuerySphere(const glm::vec3 &center, f32 radius, Callback &&cb, u32 layer_mask = ~0u) const {
    SpatialQueryScratch scratch;
    QuerySphere(center, radius, cb, scratch, layer_mask);
  }

  template <typename Callback>
  void QuerySphere(const glm::vec3 &center, f32 radius, Callback &&cb, SpatialQueryScratch &scratch,
                   u32 layer_mask = ~0u) const {
    if (live_count_ == 0u || layer_mask == 0u || !Finite(center) || !std::isfinite(radius) ||
        radius < 0.0f)
      return;
    const f64 r = static_cast<f64>(radius);
    const f64 r2 = r * r;
    const auto clamp_f32 = [](f64 v) noexcept -> f32 {
      constexpr f64 kMax = static_cast<f64>(F32_MAX);
      return static_cast<f32>(std::clamp(v, -kMax, kMax));
    };
    const Aabb box{
        .min = {clamp_f32(static_cast<f64>(center.x) - r),
                clamp_f32(static_cast<f64>(center.y) - r),
                clamp_f32(static_cast<f64>(center.z) - r)},
        .max = {clamp_f32(static_cast<f64>(center.x) + r),
                clamp_f32(static_cast<f64>(center.y) + r),
                clamp_f32(static_cast<f64>(center.z) + r)},
    };
    VisitOverlaps(box, cb, scratch, layer_mask, [&](const Aabb &bounds) noexcept {
      return PointToAABBDistanceSqDouble(center, bounds) <= r2;
    });
  }

  /// Tests every entry: a per-cell plane rejection would disagree with the per-box test near
  /// frustum corners.
  template <typename Callback>
  void QueryFrustum(std::span<const glm::vec4, 6> planes, Callback &&cb,
                    u32 layer_mask = ~0u) const {
    if (live_count_ == 0u || layer_mask == 0u || !detail::FrustumPlanesFinite(planes))
      return;
    for (const Entry &e : entries_) {
      if (e.alive && (e.layer_mask & layer_mask) != 0u &&
          detail::AabbTouchesFrustum(e.bounds, planes)) {
        if (!detail::Visit(cb, e.id))
          return;
      }
    }
  }

  /// Amanatides-Woo 3D voxel DDA over [t_start, t_end] along unit `dir`. `visitor(SpatialCellCoord
  /// cell, f32 t_enter)` returns false to terminate early.
  template <typename VisitorFn>
  void TraverseRayCells(const glm::vec3 &origin, const glm::vec3 &unit_dir, f32 t_start, f32 t_end,
                        VisitorFn &&visitor) const {
    if (!Finite(origin) || !Finite(unit_dir) || !std::isfinite(t_start) || !std::isfinite(t_end) ||
        t_end < t_start)
      return;

    const glm::vec3 start_pos = origin + unit_dir * t_start;
    if (!Finite(start_pos))
      return;
    SpatialCellCoord cell = WorldToCell(start_pos);

    i32 step[3] = {0, 0, 0};
    double t_max[3] = {F32_MAX, F32_MAX, F32_MAX};
    double t_delta[3] = {F32_MAX, F32_MAX, F32_MAX};

    const i32 cell_arr[3] = {cell.x, cell.y, cell.z};
    const f32 origin_arr[3] = {start_pos.x, start_pos.y, start_pos.z};
    const f32 dir_arr[3] = {unit_dir.x, unit_dir.y, unit_dir.z};

    for (int a = 0; a < 3; ++a) {
      const f32 d = dir_arr[a];
      if (std::abs(d) < 1e-8f)
        continue;
      const double inv_d = 1.0 / static_cast<double>(d);
      if (d > 0.0f) {
        step[a] = 1;
        const double next = (static_cast<double>(cell_arr[a]) + 1.0) * cell_size_;
        t_max[a] = t_start + (next - origin_arr[a]) * inv_d;
        t_delta[a] = cell_size_ * inv_d;
      } else {
        step[a] = -1;
        const double next = static_cast<double>(cell_arr[a]) * cell_size_;
        t_max[a] = t_start + (next - origin_arr[a]) * inv_d;
        t_delta[a] = -cell_size_ * inv_d;
      }
    }

    f32 t_enter = t_start;
    for (u32 visited = 0; visited < 4194304; ++visited) {
      if (!visitor(cell, t_enter))
        break;

      int axis = 0;
      if (t_max[1] < t_max[axis])
        axis = 1;
      if (t_max[2] < t_max[axis])
        axis = 2;

      const double t_next = t_max[axis];
      if (t_next > t_end || t_next >= F32_MAX * 0.5f)
        break;

      if (!std::isfinite(t_next) || !(t_next + t_delta[axis] > t_next))
        break;
      const i32 c = axis == 0 ? cell.x : axis == 1 ? cell.y : cell.z;
      if ((step[axis] > 0 && c >= 2147483646) || (step[axis] < 0 && c <= -2147483647))
        break;
      t_enter = static_cast<f32>(t_next);
      if (axis == 0)
        cell.x += step[0];
      else if (axis == 1)
        cell.y += step[1];
      else
        cell.z += step[2];
      t_max[axis] += t_delta[axis];
    }
  }

  template <typename Callback>
  void QueryRay(const glm::vec3 &origin, const glm::vec3 &direction, f32 max_distance,
                Callback &&cb, u32 layer_mask = ~0u) const {
    SpatialQueryScratch scratch;
    QueryRay(origin, direction, max_distance, cb, scratch, layer_mask);
  }

  template <typename Callback>
  void QueryRay(const glm::vec3 &origin, const glm::vec3 &direction, f32 max_distance,
                Callback &&cb, SpatialQueryScratch &scratch, u32 layer_mask = ~0u) const {
    glm::vec3 unit_dir{};
    glm::vec3 inv_dir{};
    if (layer_mask == 0u || !ValidateRay(origin, direction, max_distance, unit_dir, inv_dir))
      return;

    scratch.BeginQuery(entries_.size());
    f32 current_max = max_distance;

    const auto consider = [&](u32 slot) {
      if (!scratch.MarkVisited(slot))
        return true;
      const Entry &e = entries_[slot];
      f32 hit = 0.0f;
      if ((e.layer_mask & layer_mask) == 0u ||
          !detail::RayIntersectsAabb(origin, inv_dir, current_max, e.bounds, hit))
        return true;
      return detail::VisitRay(cb, e.id, hit, current_max);
    };

    // Oversized entries first so an early hit can tighten the grid walk.
    for (const u32 slot : oversized_slots_) {
      if (!consider(slot))
        return;
    }

    f32 t_start = 0.0f;
    f32 t_end = 0.0f;
    if (!ClipRayToActiveBounds(origin, inv_dir, current_max, t_start, t_end))
      return;
    TraverseRayCells(origin, unit_dir, t_start, t_end,
                     [&](const SpatialCellCoord &coord, f32 t_enter) -> bool {
                       if (t_enter > current_max)
                         return false;
                       const auto it = cells_.find(coord);
                       if (it == cells_.end())
                         return true;
                       for (const u32 slot : it->second) {
                         if (!consider(slot))
                           return false;
                       }
                       return true;
                     });
  }

  /// Closest ray hit within `max_distance`; equal distances resolve to the smallest id.
  [[nodiscard]] std::optional<RayHit> QueryRayClosest(const glm::vec3 &origin,
                                                      const glm::vec3 &direction,
                                                      f32 max_distance = F32_MAX,
                                                      u32 layer_mask = ~0u) const {
    std::optional<RayHit> best;
    f32 limit = max_distance;
    QueryRay(
        origin, direction, max_distance,
        [&](u64 id, f32 distance) noexcept {
          if (!best || distance < best->distance || (distance == best->distance && id < best->id)) {
            best = RayHit{id, distance};
            limit = distance;
          }
          // A hit at distance zero must not stop the search: a smaller id may tie.
          return std::max(limit, std::numeric_limits<f32>::denorm_min());
        },
        layer_mask);
    return best;
  }

  /// Nearest-neighbor query within `max_radius` filtered by `layer_mask`. Returns std::nullopt when
  /// no matching entry lies within `max_radius`.
  [[nodiscard]] std::optional<NearestHit>
  QueryNearest(const glm::vec3 &pos, f32 max_radius = F32_MAX, u32 layer_mask = 0xFFFFFFFFu) const {
    SpatialQueryScratch local_scratch;
    return QueryNearest(pos, max_radius, local_scratch, layer_mask);
  }

  [[nodiscard]] std::optional<NearestHit> QueryNearest(const glm::vec3 &pos, f32 max_radius,
                                                       SpatialQueryScratch &scratch,
                                                       u32 layer_mask = 0xFFFFFFFFu) const {
    scratch.nearest_hits.clear();
    QueryKNearest(pos, 1u, max_radius, scratch, scratch.nearest_hits, layer_mask);
    if (scratch.nearest_hits.empty())
      return std::nullopt;
    return scratch.nearest_hits[0];
  }

  /// K-nearest-neighbor query within `max_radius` filtered by `layer_mask`. Appends up to `k`
  /// deduplicated hits sorted by ascending (distance_sq, id).
  void QueryKNearest(const glm::vec3 &pos, u32 k, f32 max_radius, std::vector<NearestHit> &out_hits,
                     u32 layer_mask = 0xFFFFFFFFu) const {
    SpatialQueryScratch local_scratch;
    QueryKNearest(pos, k, max_radius, local_scratch, out_hits, layer_mask);
  }

  void QueryKNearest(const glm::vec3 &pos, u32 k, f32 max_radius, SpatialQueryScratch &scratch,
                     std::vector<NearestHit> &out_hits, u32 layer_mask = 0xFFFFFFFFu) const {
    if (live_count_ == 0u || k == 0u || layer_mask == 0u || !Finite(pos) ||
        std::isnan(max_radius) || max_radius < 0.0f) {
      return;
    }

    const f32 max_r2 = (max_radius >= 1.8e19f) ? F32_MAX : (max_radius * max_radius);
    scratch.BeginQuery(entries_.size());

    // Maintain a max-heap of the best `k` hits (worst hit at top) so we can
    // tighten the search radius dynamically.
    const auto worse_first = [](const NearestHit &a, const NearestHit &b) noexcept {
      return a.distance_sq != b.distance_sq ? a.distance_sq < b.distance_sq : a.id < b.id;
    };

    std::vector<NearestHit> &heap = scratch.nearest_heap;
    heap.clear();
    const u32 target_cap = std::min<u32>(k, live_count_);
    if (heap.capacity() < target_cap)
      heap.reserve(target_cap);
    f32 search_r2 = max_r2;

    const auto consider_slot = [&](u32 slot) {
      if (!scratch.MarkVisited(slot))
        return;
      const Entry &e = entries_[slot];
      if ((e.layer_mask & layer_mask) == 0u)
        return;
      const f32 d2 = PointToAABBDistanceSq(pos, e.bounds);
      if (d2 > search_r2)
        return;
      const NearestHit cand{e.id, d2};
      if (heap.size() < k) {
        heap.push_back(cand);
        if (heap.size() == k) {
          std::make_heap(heap.begin(), heap.end(), worse_first);
          search_r2 = heap.front().distance_sq;
        }
      } else if (worse_first(cand, heap.front())) {
        std::pop_heap(heap.begin(), heap.end(), worse_first);
        heap.back() = cand;
        std::push_heap(heap.begin(), heap.end(), worse_first);
        search_r2 = heap.front().distance_sq;
      }
    };

    // Oversized entries first so close oversized hits tighten search_r2.
    for (const u32 slot : oversized_slots_)
      consider_slot(slot);

    if (bounds_valid_) {
      const SpatialCellCoord center = WorldToCell(pos);
      const auto visit_cell = [&](const SpatialCellCoord &coord) {
        const auto it = cells_.find(coord);
        if (it == cells_.end())
          return;
        if (heap.size() == k &&
            PointToCellDistanceSqDouble(pos, coord) > static_cast<f64>(search_r2))
          return;
        for (const u32 slot : it->second)
          consider_slot(slot);
      };

      const i64 dx_max = std::max(std::abs(static_cast<i64>(center.x) - min_active_cell_.x),
                                  std::abs(static_cast<i64>(center.x) - max_active_cell_.x));
      const i64 dy_max = std::max(std::abs(static_cast<i64>(center.y) - min_active_cell_.y),
                                  std::abs(static_cast<i64>(center.y) - max_active_cell_.y));
      const i64 dz_max = std::max(std::abs(static_cast<i64>(center.z) - min_active_cell_.z),
                                  std::abs(static_cast<i64>(center.z) - max_active_cell_.z));
      const i64 max_active_shell = std::max({dx_max, dy_max, dz_max});
      const f64 raw_radius_shell = std::ceil(static_cast<f64>(max_radius) * inv_cell_size_) + 1.0;
      const i64 max_shell = (!std::isfinite(raw_radius_shell) ||
                             raw_radius_shell >= static_cast<f64>(max_active_shell))
                                ? max_active_shell
                                : static_cast<i64>(raw_radius_shell);

      bool fell_back_to_scan = false;
      for (i64 shell = 0; shell <= max_shell; ++shell) {
        if (shell > 0) {
          // Exact lower bound on squared distance from `pos` to any cell at
          // Chebyshev distance `shell` from `center`.
          const double inner_min_x = static_cast<double>(center.x - (shell - 1)) * cell_size_;
          const double inner_max_x = static_cast<double>(center.x + shell) * cell_size_;
          const double inner_min_y = static_cast<double>(center.y - (shell - 1)) * cell_size_;
          const double inner_max_y = static_cast<double>(center.y + shell) * cell_size_;
          const double inner_min_z = static_cast<double>(center.z - (shell - 1)) * cell_size_;
          const double inner_max_z = static_cast<double>(center.z + shell) * cell_size_;
          const double min_d = std::min({
              std::max(0.0, static_cast<double>(pos.x) - inner_min_x),
              std::max(0.0, inner_max_x - static_cast<double>(pos.x)),
              std::max(0.0, static_cast<double>(pos.y) - inner_min_y),
              std::max(0.0, inner_max_y - static_cast<double>(pos.y)),
              std::max(0.0, static_cast<double>(pos.z) - inner_min_z),
              std::max(0.0, inner_max_z - static_cast<double>(pos.z)),
          });
          if (min_d * min_d > static_cast<double>(search_r2))
            break;

          // Switch to active-cell scan if the next shell surface exceeds the
          // total number of occupied cells.
          const double side = static_cast<double>(2 * shell + 1);
          const double shell_cells =
              side * side * side - (side - 2.0) * (side - 2.0) * (side - 2.0);
          if (shell_cells > static_cast<double>(cells_.size())) {
            fell_back_to_scan = true;
            break;
          }
        }

        const i32 min_x = static_cast<i32>(std::max<i64>(center.x - shell, min_active_cell_.x));
        const i32 max_x = static_cast<i32>(std::min<i64>(center.x + shell, max_active_cell_.x));
        const i32 min_y = static_cast<i32>(std::max<i64>(center.y - shell, min_active_cell_.y));
        const i32 max_y = static_cast<i32>(std::min<i64>(center.y + shell, max_active_cell_.y));
        const i32 min_z = static_cast<i32>(std::max<i64>(center.z - shell, min_active_cell_.z));
        const i32 max_z = static_cast<i32>(std::min<i64>(center.z + shell, max_active_cell_.z));
        if (min_x > max_x || min_y > max_y || min_z > max_z)
          continue;

        if (shell == 0) {
          visit_cell(center);
        } else {
          const i64 lo_x = static_cast<i64>(center.x) - shell;
          const i64 hi_x = static_cast<i64>(center.x) + shell;
          const i64 lo_y = static_cast<i64>(center.y) - shell;
          const i64 hi_y = static_cast<i64>(center.y) + shell;
          const i64 lo_z = static_cast<i64>(center.z) - shell;
          const i64 hi_z = static_cast<i64>(center.z) + shell;

          for (i32 z = min_z; z <= max_z; ++z) {
            const bool on_z = (static_cast<i64>(z) == lo_z || static_cast<i64>(z) == hi_z);
            for (i32 y = min_y; y <= max_y; ++y) {
              const bool on_yz =
                  on_z || (static_cast<i64>(y) == lo_y || static_cast<i64>(y) == hi_y);
              if (on_yz) {
                for (i32 x = min_x; x <= max_x; ++x)
                  visit_cell(SpatialCellCoord{x, y, z});
              } else {
                if (lo_x >= min_x && lo_x <= max_x)
                  visit_cell(SpatialCellCoord{static_cast<i32>(lo_x), y, z});
                if (hi_x != lo_x && hi_x >= min_x && hi_x <= max_x)
                  visit_cell(SpatialCellCoord{static_cast<i32>(hi_x), y, z});
              }
            }
          }
        }
      }

      if (fell_back_to_scan) {
        for (const auto &[coord, slots] : cells_) {
          if (PointToCellDistanceSqDouble(pos, coord) > static_cast<f64>(search_r2))
            continue;
          for (const u32 slot : slots)
            consider_slot(slot);
        }
      }
    }

    std::sort(heap.begin(), heap.end(), worse_first);
    out_hits.insert(out_hits.end(), heap.begin(), heap.end());
  }

private:
  struct Entry {
    u64 id = 0u;
    world::AABB bounds{};
    SpatialCellCoord min_cell{};
    SpatialCellCoord max_cell{};
    u32 layer_mask = 0xFFFFFFFFu;
    bool alive = false;
    bool oversized = false;
  };

  template <typename Callback, typename Overlaps>
  void VisitOverlaps(const Aabb &range, Callback &cb, SpatialQueryScratch &scratch, u32 layer_mask,
                     const Overlaps &overlaps) const {
    scratch.BeginQuery(entries_.size());
    bool keep_going = true;
    const auto consider = [&](u32 slot) {
      const Entry &e = entries_[slot];
      if (keep_going && (e.layer_mask & layer_mask) != 0u && overlaps(e.bounds))
        keep_going = detail::Visit(cb, e.id);
    };
    ForEachCandidateCell(WorldToCell(range.min), WorldToCell(range.max),
                         [&](const SpatialCellCoord &, const std::vector<u32> &slots) {
                           for (const u32 slot : slots) {
                             if (keep_going && scratch.MarkVisited(slot))
                               consider(slot);
                           }
                         });
    for (const u32 slot : oversized_slots_)
      consider(slot);
  }

  static bool Finite(const glm::vec3 &v) noexcept {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
  }
  static bool ValidBounds(const world::AABB &b) noexcept {
    return Finite(b.min) && Finite(b.max) && glm::all(glm::lessThanEqual(b.min, b.max));
  }
  [[nodiscard]] bool FitsInGrid(const world::AABB &b) const noexcept {
    const auto in_range = [&](f32 v) noexcept -> bool {
      const f64 c = std::floor(static_cast<f64>(v) * inv_cell_size_);
      return std::isfinite(c) && c >= -2147483647.0 && c <= 2147483646.0;
    };
    return in_range(b.min.x) && in_range(b.min.y) && in_range(b.min.z) && in_range(b.max.x) &&
           in_range(b.max.y) && in_range(b.max.z);
  }
  [[nodiscard]] bool IsOversized(const SpatialCellCoord &min_c,
                                 const SpatialCellCoord &max_c) const noexcept {
    const double dx = static_cast<double>(max_c.x) - static_cast<double>(min_c.x) + 1.0;
    const double dy = static_cast<double>(max_c.y) - static_cast<double>(min_c.y) + 1.0;
    const double dz = static_cast<double>(max_c.z) - static_cast<double>(min_c.z) + 1.0;
    return (dx * dy * dz) > static_cast<double>(max_cells_per_entry_);
  }

  [[nodiscard]] static MOSAIC_INLINE f32 PointToAABBDistanceSq(const glm::vec3 &p,
                                                               const world::AABB &box) noexcept {
    const glm::vec3 closest = glm::clamp(p, box.min, box.max);
    const glm::vec3 diff = p - closest;
    return glm::dot(diff, diff);
  }

  [[nodiscard]] static MOSAIC_INLINE f64
  PointToAABBDistanceSqDouble(const glm::vec3 &p, const world::AABB &box) noexcept {
    const auto axis_dist = [](f64 pv, f64 bmin, f64 bmax) noexcept -> f64 {
      if (pv < bmin)
        return bmin - pv;
      if (pv > bmax)
        return pv - bmax;
      return 0.0;
    };
    const f64 dx =
        axis_dist(static_cast<f64>(p.x), static_cast<f64>(box.min.x), static_cast<f64>(box.max.x));
    const f64 dy =
        axis_dist(static_cast<f64>(p.y), static_cast<f64>(box.min.y), static_cast<f64>(box.max.y));
    const f64 dz =
        axis_dist(static_cast<f64>(p.z), static_cast<f64>(box.min.z), static_cast<f64>(box.max.z));
    return dx * dx + dy * dy + dz * dz;
  }

  [[nodiscard]] MOSAIC_INLINE f64
  PointToCellDistanceSqDouble(const glm::vec3 &p, const SpatialCellCoord &c) const noexcept {
    const f64 cs = static_cast<f64>(cell_size_);
    const auto axis_dist = [cs](f64 pv, i32 ci) noexcept -> f64 {
      const f64 bmin = static_cast<f64>(ci) * cs;
      const f64 bmax = static_cast<f64>(ci + 1) * cs;
      if (pv < bmin)
        return bmin - pv;
      if (pv > bmax)
        return pv - bmax;
      return 0.0;
    };
    const f64 dx = axis_dist(static_cast<f64>(p.x), c.x);
    const f64 dy = axis_dist(static_cast<f64>(p.y), c.y);
    const f64 dz = axis_dist(static_cast<f64>(p.z), c.z);
    return dx * dx + dy * dy + dz * dz;
  }

  void ExpandActiveBounds(const SpatialCellCoord &min_c, const SpatialCellCoord &max_c) noexcept {
    if (!bounds_valid_) {
      min_active_cell_ = min_c;
      max_active_cell_ = max_c;
      bounds_valid_ = true;
    } else {
      min_active_cell_.x = std::min(min_active_cell_.x, min_c.x);
      min_active_cell_.y = std::min(min_active_cell_.y, min_c.y);
      min_active_cell_.z = std::min(min_active_cell_.z, min_c.z);
      max_active_cell_.x = std::max(max_active_cell_.x, max_c.x);
      max_active_cell_.y = std::max(max_active_cell_.y, max_c.y);
      max_active_cell_.z = std::max(max_active_cell_.z, max_c.z);
    }
  }

  [[nodiscard]] bool IsOnActiveBoundary(const SpatialCellCoord &c) const noexcept {
    return bounds_valid_ &&
           (c.x == min_active_cell_.x || c.x == max_active_cell_.x || c.y == min_active_cell_.y ||
            c.y == max_active_cell_.y || c.z == min_active_cell_.z || c.z == max_active_cell_.z);
  }

  void RecomputeActiveBounds() noexcept {
    if (cells_.empty()) {
      bounds_valid_ = false;
      min_active_cell_ = {};
      max_active_cell_ = {};
      return;
    }
    auto it = cells_.begin();
    min_active_cell_ = it->first;
    max_active_cell_ = it->first;
    ++it;
    for (; it != cells_.end(); ++it) {
      const SpatialCellCoord &c = it->first;
      min_active_cell_.x = std::min(min_active_cell_.x, c.x);
      min_active_cell_.y = std::min(min_active_cell_.y, c.y);
      min_active_cell_.z = std::min(min_active_cell_.z, c.z);
      max_active_cell_.x = std::max(max_active_cell_.x, c.x);
      max_active_cell_.y = std::max(max_active_cell_.y, c.y);
      max_active_cell_.z = std::max(max_active_cell_.z, c.z);
    }
    bounds_valid_ = true;
  }

  [[nodiscard]] bool ValidateRay(const glm::vec3 &origin, const glm::vec3 &direction,
                                 f32 max_distance, glm::vec3 &out_unit_dir,
                                 glm::vec3 &out_inv_dir) const noexcept {
    if (live_count_ == 0u || !Finite(origin) || std::isnan(max_distance) || max_distance < 0.0f)
      return false;
    const f32 len_sq = glm::dot(direction, direction);
    if (!std::isfinite(len_sq) || len_sq <= 1e-12f)
      return false;
    out_unit_dir = direction * (1.0f / std::sqrt(len_sq));
    out_inv_dir = detail::InverseDirection(out_unit_dir);
    return true;
  }

  [[nodiscard]] bool ClipRayToActiveBounds(const glm::vec3 &origin, const glm::vec3 &inv_dir,
                                           f32 max_dist, f32 &out_t_start,
                                           f32 &out_t_end) const noexcept {
    if (!bounds_valid_)
      return false;

    const f64 cs = static_cast<f64>(cell_size_);
    const f64 active_min[3] = {static_cast<f64>(min_active_cell_.x) * cs,
                               static_cast<f64>(min_active_cell_.y) * cs,
                               static_cast<f64>(min_active_cell_.z) * cs};
    const f64 active_max[3] = {static_cast<f64>(max_active_cell_.x + 1) * cs,
                               static_cast<f64>(max_active_cell_.y + 1) * cs,
                               static_cast<f64>(max_active_cell_.z + 1) * cs};

    f64 tmin = 0.0;
    f64 tmax = static_cast<f64>(max_dist);
    for (int a = 0; a < 3; ++a) {
      const f64 inv_d = static_cast<f64>(inv_dir[a]);
      const f64 orig = static_cast<f64>(origin[a]);
      if (inv_d == 0.0) {
        if (orig < active_min[a] || orig > active_max[a])
          return false;
      } else {
        f64 t0 = (active_min[a] - orig) * inv_d;
        f64 t1 = (active_max[a] - orig) * inv_d;
        if (t0 > t1)
          std::swap(t0, t1);
        tmin = std::max(tmin, t0);
        tmax = std::min(tmax, t1);
        if (tmin > tmax)
          return false;
      }
    }

    constexpr f64 kMaxF32 = static_cast<f64>(F32_MAX);
    out_t_start = static_cast<f32>(std::clamp(tmin, 0.0, kMaxF32));
    out_t_end = static_cast<f32>(std::clamp(tmax, 0.0, kMaxF32));
    return true;
  }

  bool RemoveSlotFromCell(const SpatialCellCoord &coord, u32 slot) {
    const auto it = cells_.find(coord);
    if (it == cells_.end())
      return false;
    auto &vec = it->second;
    for (std::size_t i = 0; i < vec.size(); ++i) {
      if (vec[i] == slot) {
        vec[i] = vec.back();
        vec.pop_back();
        break;
      }
    }
    if (vec.empty()) {
      const bool on_boundary = IsOnActiveBoundary(coord);
      cells_.erase(it);
      return on_boundary;
    }
    return false;
  }

  void RemoveSlotFromOversized(u32 slot) noexcept {
    for (std::size_t i = 0; i < oversized_slots_.size(); ++i) {
      if (oversized_slots_[i] == slot) {
        oversized_slots_[i] = oversized_slots_.back();
        oversized_slots_.pop_back();
        return;
      }
    }
  }

  static bool CellInsideRange(const SpatialCellCoord &c, const SpatialCellCoord &min_c,
                              const SpatialCellCoord &max_c) noexcept {
    return c.x >= min_c.x && c.x <= max_c.x && c.y >= min_c.y && c.y <= max_c.y && c.z >= min_c.z &&
           c.z <= max_c.z;
  }

  [[nodiscard]] bool ClampToActiveRange(SpatialCellCoord &min_c,
                                        SpatialCellCoord &max_c) const noexcept {
    if (!bounds_valid_)
      return false;
    min_c.x = std::max(min_c.x, min_active_cell_.x);
    min_c.y = std::max(min_c.y, min_active_cell_.y);
    min_c.z = std::max(min_c.z, min_active_cell_.z);
    max_c.x = std::min(max_c.x, max_active_cell_.x);
    max_c.y = std::min(max_c.y, max_active_cell_.y);
    max_c.z = std::min(max_c.z, max_active_cell_.z);
    return min_c.x <= max_c.x && min_c.y <= max_c.y && min_c.z <= max_c.z;
  }

  [[nodiscard]] bool ShouldScanActiveCells(const SpatialCellCoord &min_c,
                                           const SpatialCellCoord &max_c) const noexcept {
    const std::size_t active = cells_.size();
    const std::size_t sx =
        static_cast<std::size_t>(static_cast<i64>(max_c.x) - static_cast<i64>(min_c.x)) + 1u;
    const std::size_t sy =
        static_cast<std::size_t>(static_cast<i64>(max_c.y) - static_cast<i64>(min_c.y)) + 1u;
    const std::size_t sz =
        static_cast<std::size_t>(static_cast<i64>(max_c.z) - static_cast<i64>(min_c.z)) + 1u;
    if (sx > active || sy > active / sx)
      return true;
    return sz > active / (sx * sy);
  }

  /// Visits occupied cells overlapping [min_c, max_c] in O(min(query_volume, active_cells)).
  template <typename CellFn>
  void ForEachCandidateCell(SpatialCellCoord min_c, SpatialCellCoord max_c, CellFn &&fn) const {
    if (!ClampToActiveRange(min_c, max_c))
      return;
    if (ShouldScanActiveCells(min_c, max_c)) {
      for (const auto &[coord, slots] : cells_) {
        if (CellInsideRange(coord, min_c, max_c))
          fn(coord, slots);
      }
      return;
    }
    for (i32 z = min_c.z; z <= max_c.z; ++z) {
      for (i32 y = min_c.y; y <= max_c.y; ++y) {
        for (i32 x = min_c.x; x <= max_c.x; ++x) {
          const SpatialCellCoord coord{x, y, z};
          const auto it = cells_.find(coord);
          if (it != cells_.end())
            fn(coord, it->second);
        }
      }
    }
  }

  void UpdateSlot(u32 slot, const world::AABB &new_bounds) {
    Entry &e = entries_[slot];
    const SpatialCellCoord new_a = WorldToCell(new_bounds.min);
    const SpatialCellCoord new_b = WorldToCell(new_bounds.max);
    const bool new_oversized = !FitsInGrid(new_bounds) || IsOversized(new_a, new_b);
    e.bounds = new_bounds;

    if (e.oversized && new_oversized) {
      e.min_cell = new_a;
      e.max_cell = new_b;
      return;
    }

    if (e.oversized && !new_oversized) {
      RemoveSlotFromOversized(slot);
      for (i32 z = new_a.z; z <= new_b.z; ++z)
        for (i32 y = new_a.y; y <= new_b.y; ++y)
          for (i32 x = new_a.x; x <= new_b.x; ++x)
            cells_[SpatialCellCoord{x, y, z}].push_back(slot);
      e.min_cell = new_a;
      e.max_cell = new_b;
      e.oversized = false;
      ExpandActiveBounds(new_a, new_b);
      return;
    }

    if (!e.oversized && new_oversized) {
      bool boundary_removed = false;
      for (i32 z = e.min_cell.z; z <= e.max_cell.z; ++z)
        for (i32 y = e.min_cell.y; y <= e.max_cell.y; ++y)
          for (i32 x = e.min_cell.x; x <= e.max_cell.x; ++x)
            boundary_removed |= RemoveSlotFromCell(SpatialCellCoord{x, y, z}, slot);
      oversized_slots_.push_back(slot);
      e.min_cell = new_a;
      e.max_cell = new_b;
      e.oversized = true;
      if (cells_.empty()) {
        bounds_valid_ = false;
        min_active_cell_ = {};
        max_active_cell_ = {};
      } else if (boundary_removed) {
        RecomputeActiveBounds();
      }
      return;
    }

    // Fast path: cell footprint unchanged - zero hash lookups.
    if (new_a == e.min_cell && new_b == e.max_cell)
      return;

    const SpatialCellCoord old_a = e.min_cell;
    const SpatialCellCoord old_b = e.max_cell;

    bool boundary_removed = false;
    for (i32 z = old_a.z; z <= old_b.z; ++z)
      for (i32 y = old_a.y; y <= old_b.y; ++y)
        for (i32 x = old_a.x; x <= old_b.x; ++x) {
          const SpatialCellCoord c{x, y, z};
          if (!CellInsideRange(c, new_a, new_b))
            boundary_removed |= RemoveSlotFromCell(c, slot);
        }

    for (i32 z = new_a.z; z <= new_b.z; ++z)
      for (i32 y = new_a.y; y <= new_b.y; ++y)
        for (i32 x = new_a.x; x <= new_b.x; ++x) {
          const SpatialCellCoord c{x, y, z};
          if (!CellInsideRange(c, old_a, old_b))
            cells_[c].push_back(slot);
        }

    e.min_cell = new_a;
    e.max_cell = new_b;
    if (boundary_removed)
      RecomputeActiveBounds();
    else
      ExpandActiveBounds(new_a, new_b);
  }

  f32 cell_size_ = 8.0f;
  f64 inv_cell_size_ = 0.125;
  u32 max_cells_per_entry_ = 64u;

  std::unordered_map<SpatialCellCoord, std::vector<u32>, SpatialCellHash> cells_;
  std::vector<u32> oversized_slots_;
  std::vector<Entry> entries_;
  std::unordered_map<u64, u32> id_to_slot_;
  std::vector<u32> free_slots_;
  u32 live_count_ = 0u;

  /// Bounding cell range for ray DDA and range clamping (kept current on every mutation so
  /// const queries remain strictly read-only).
  SpatialCellCoord min_active_cell_{};
  SpatialCellCoord max_active_cell_{};
  bool bounds_valid_ = false;
};

} // namespace mosaic::spatial
