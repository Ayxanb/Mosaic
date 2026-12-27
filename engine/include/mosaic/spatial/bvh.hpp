#pragma once

// Dynamic 3D Bounding Volume Hierarchy (Rank 2, header-only).
// Supports O(log N) incremental Insert/Update/Remove with fat-AABB hysteresis,
// exact SAH branch-and-bound sibling selection, AVL height-balancing and
// surface-area-reducing rotations on refit, and allocation-free fixed-stack
// queries (AABB, sphere, 6-plane frustum, ordered slab raycast with
// max-distance tightening, and distance-ordered nearest query). All const query methods are
// safe for concurrent worker readers.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/math/aabb.hpp>
#include <mosaic/math/math.hpp>
#include <mosaic/spatial/query.hpp>

namespace mosaic::spatial {

/// Non-finite or negative margin and multiplier fall back to the defaults.
struct DynamicBvhConfig {
  /// Margin expanded around all 6 faces of a leaf's fat AABB on insert/re-insert.
  f32 fat_margin = 0.2f;
  /// Predictive multiplier applied along displacement when re-inserting a moving leaf.
  f32 displacement_multiplier = 2.0f;
  /// Optional initial node pool reservation (2 * expected_leaves is typical).
  u32 initial_capacity = 0u;
};

/// Dynamic AABB tree keyed by caller ids, with the query set of query.hpp. Leaves keep the exact
/// box for queries and an enlarged one so that small moves do not restructure the tree. Mutation
/// needs exclusive access; const queries may run concurrently. Non-finite or inverted boxes are
/// rejected.
class DynamicBvh {
public:
  static constexpr u32 kNullNode = 0xFFFFFFFFu;
  static constexpr std::size_t kTraversalStackCapacity = 256u;

  explicit DynamicBvh(const DynamicBvhConfig &cfg = {})
      : fat_margin_(std::isfinite(cfg.fat_margin) && cfg.fat_margin >= 0.0f ? cfg.fat_margin
                                                                            : 0.2f),
        displacement_multiplier_(std::isfinite(cfg.displacement_multiplier) &&
                                         cfg.displacement_multiplier >= 0.0f
                                     ? cfg.displacement_multiplier
                                     : 2.0f) {
    if (cfg.initial_capacity > 0u) {
      nodes_.reserve(cfg.initial_capacity);
      id_to_node_.reserve(cfg.initial_capacity / 2u + 1u);
    }
  }

  void Reserve(std::size_t leaf_capacity) {
    nodes_.reserve(leaf_capacity * 2u);
    id_to_node_.reserve(leaf_capacity);
  }

  void Clear() noexcept {
    nodes_.clear();
    id_to_node_.clear();
    insert_heap_.clear();
    root_ = kNullNode;
    free_list_ = kNullNode;
    leaf_count_ = 0u;
    reinsert_count_ = 0u;
  }

  [[nodiscard]] MOSAIC_INLINE std::size_t Count() const noexcept { return leaf_count_; }
  [[nodiscard]] MOSAIC_INLINE bool Empty() const noexcept { return leaf_count_ == 0u; }

  [[nodiscard]] MOSAIC_INLINE i32 Height() const noexcept {
    return root_ == kNullNode ? 0 : nodes_[root_].height;
  }

  [[nodiscard]] MOSAIC_INLINE u64 ReinsertCount() const noexcept { return reinsert_count_; }

  [[nodiscard]] bool Contains(u64 id) const noexcept {
    return id_to_node_.find(id) != id_to_node_.end();
  }

  /// Returns the exact tight AABB stored for `id`, or std::nullopt if absent.
  [[nodiscard]] std::optional<Aabb> Bounds(u64 id) const noexcept {
    const auto it = id_to_node_.find(id);
    if (it == id_to_node_.end())
      return std::nullopt;
    return nodes_[it->second].tight_aabb;
  }

  /// Returns the enlarged fat AABB used internally for `id`, or std::nullopt if absent.
  [[nodiscard]] std::optional<Aabb> FatBounds(u64 id) const noexcept {
    const auto it = id_to_node_.find(id);
    if (it == id_to_node_.end())
      return std::nullopt;
    return nodes_[it->second].aabb;
  }

  /// Insert an entity by 3D AABB. If `id` already exists, updates its bounds.
  void Insert(u64 id, const Aabb &bounds) {
    if (!ValidBounds(bounds))
      return;
    if (id_to_node_.find(id) != id_to_node_.end()) {
      (void)Update(id, bounds);
      return;
    }

    const u32 leaf = AllocateNode();
    nodes_[leaf].aabb = MakeFatAabb(bounds, glm::vec3(0.0f));
    nodes_[leaf].tight_aabb = bounds;
    nodes_[leaf].id = id;
    nodes_[leaf].parent = kNullNode;
    nodes_[leaf].left = kNullNode;
    nodes_[leaf].right = kNullNode;
    nodes_[leaf].height = 0;

    id_to_node_.emplace(id, leaf);
    ++leaf_count_;
    InsertLeaf(leaf);
  }

  /// Update bounds for an existing entity with optional predictive displacement. Small movements
  /// that stay inside the leaf's fat AABB update tight_aabb in O(1) without mutating the tree
  /// hierarchy. Returns false if `id` is absent or `bounds` is invalid.
  bool Update(u64 id, const Aabb &bounds, const glm::vec3 &displacement = glm::vec3(0.0f)) {
    const auto it = id_to_node_.find(id);
    if (it == id_to_node_.end() || !ValidBounds(bounds))
      return false;

    const u32 leaf = it->second;
    nodes_[leaf].tight_aabb = bounds;

    // Fast path: new bounds remain inside the existing fat AABB and the fat
    // AABB is not excessively bloated from a large shrink.
    if (ContainsAabb(nodes_[leaf].aabb, bounds)) {
      const Aabb expected_fat = MakeFatAabb(bounds, displacement);
      const f32 fat_sa = SurfaceArea(nodes_[leaf].aabb);
      const f32 expected_sa = SurfaceArea(expected_fat);
      if (fat_sa <= expected_sa * 4.0f + 1e-4f)
        return true;
    }

    RemoveLeaf(leaf);
    nodes_[leaf].aabb = MakeFatAabb(bounds, displacement);
    nodes_[leaf].parent = kNullNode;
    nodes_[leaf].left = kNullNode;
    nodes_[leaf].right = kNullNode;
    nodes_[leaf].height = 0;
    InsertLeaf(leaf);
    ++reinsert_count_;
    return true;
  }

  bool Remove(u64 id) {
    const auto it = id_to_node_.find(id);
    if (it == id_to_node_.end())
      return false;

    const u32 leaf = it->second;
    RemoveLeaf(leaf);
    FreeNode(leaf);
    id_to_node_.erase(it);
    --leaf_count_;
    return true;
  }

  /// Allocation-free AABB overlap query. Callback signature: void(u64 id) or bool(u64 id) (return
  /// false to terminate early).
  template <typename Callback> void QueryAabb(const Aabb &query, Callback &&cb) const {
    if (root_ == kNullNode || !ValidBounds(query))
      return;

    TraversalStack<u32> stack;
    if (!nodes_[root_].aabb.Intersects(query))
      return;
    stack.Push(root_);

    while (!stack.Empty()) {
      const u32 idx = stack.Pop();
      const Node &node = nodes_[idx];
      if (node.IsLeaf()) {
        if (node.tight_aabb.Intersects(query)) {
          if (!detail::Visit(cb, node.id))
            return;
        }
      } else {
        if (nodes_[node.left].aabb.Intersects(query))
          stack.Push(node.left);
        if (nodes_[node.right].aabb.Intersects(query))
          stack.Push(node.right);
      }
    }
  }

  /// Sphere overlap query. Callback signature: void(u64 id) or bool(u64 id) (return false to
  /// terminate early).
  template <typename Callback>
  void QuerySphere(const glm::vec3 &center, f32 radius, Callback &&cb) const {
    if (root_ == kNullNode || !Finite(center) || !std::isfinite(radius) || radius < 0.0f)
      return;

    const f32 radius_sq = radius * radius;
    if (PointToAabbDistanceSq(center, nodes_[root_].aabb) > radius_sq)
      return;

    TraversalStack<u32> stack;
    stack.Push(root_);

    while (!stack.Empty()) {
      const u32 idx = stack.Pop();
      const Node &node = nodes_[idx];
      if (node.IsLeaf()) {
        if (PointToAabbDistanceSq(center, node.tight_aabb) <= radius_sq) {
          if (!detail::Visit(cb, node.id))
            return;
        }
      } else {
        if (PointToAabbDistanceSq(center, nodes_[node.left].aabb) <= radius_sq)
          stack.Push(node.left);
        if (PointToAabbDistanceSq(center, nodes_[node.right].aabb) <= radius_sq)
          stack.Push(node.right);
      }
    }
  }

  /// 6-plane frustum query. Each plane is glm::vec4(nx, ny, nz, d) where dot(n, p) + d >= 0 is
  /// considered inside. Subtrees completely inside all 6 planes bypass per-node plane tests.
  /// Callback signature: void(u64 id) or bool(u64 id) (return false to terminate early).
  template <typename Callback>
  void QueryFrustum(std::span<const glm::vec4, 6> planes, Callback &&cb) const {
    if (root_ == kNullNode || !detail::FrustumPlanesFinite(planes))
      return;

    struct StackEntry {
      u32 node;
      bool fully_inside;
    };

    const PlaneTest root_test = TestAabbFrustum(nodes_[root_].aabb, planes);
    if (root_test == PlaneTest::Outside)
      return;

    TraversalStack<StackEntry> stack;
    stack.Push(StackEntry{root_, root_test == PlaneTest::Inside});

    while (!stack.Empty()) {
      const StackEntry entry = stack.Pop();
      const Node &node = nodes_[entry.node];
      if (node.IsLeaf()) {
        if (entry.fully_inside || TestAabbFrustum(node.tight_aabb, planes) != PlaneTest::Outside) {
          if (!detail::Visit(cb, node.id))
            return;
        }
      } else if (entry.fully_inside) {
        stack.Push(StackEntry{node.left, true});
        stack.Push(StackEntry{node.right, true});
      } else {
        const PlaneTest left_test = TestAabbFrustum(nodes_[node.left].aabb, planes);
        if (left_test != PlaneTest::Outside)
          stack.Push(StackEntry{node.left, left_test == PlaneTest::Inside});
        const PlaneTest right_test = TestAabbFrustum(nodes_[node.right].aabb, planes);
        if (right_test != PlaneTest::Outside)
          stack.Push(StackEntry{node.right, right_test == PlaneTest::Inside});
      }
    }
  }

  /// Front-to-back ordered slab raycast; see query.hpp for the callback contract. `direction` is
  /// normalized internally.
  template <typename Callback>
  void QueryRay(const glm::vec3 &origin, const glm::vec3 &direction, f32 max_distance,
                Callback &&cb) const {
    if (root_ == kNullNode || !Finite(origin) || std::isnan(max_distance) || max_distance < 0.0f)
      return;

    const f32 len_sq = glm::dot(direction, direction);
    if (!std::isfinite(len_sq) || len_sq <= 1e-12f)
      return;

    const glm::vec3 unit_dir = direction * (1.0f / std::sqrt(len_sq));
    const glm::vec3 inv_dir = detail::InverseDirection(unit_dir);

    f32 current_max = max_distance;
    f32 root_t = 0.0f;
    if (!detail::RayIntersectsAabb(origin, inv_dir, current_max, nodes_[root_].aabb, root_t))
      return;

    struct RayStackEntry {
      u32 node;
      f32 t_min;
    };

    TraversalStack<RayStackEntry> stack;
    stack.Push(RayStackEntry{root_, root_t});

    while (!stack.Empty()) {
      const RayStackEntry entry = stack.Pop();
      if (entry.t_min > current_max)
        continue;

      const Node &node = nodes_[entry.node];
      if (node.IsLeaf()) {
        f32 leaf_t = 0.0f;
        if (detail::RayIntersectsAabb(origin, inv_dir, current_max, node.tight_aabb, leaf_t)) {
          if (!detail::VisitRay(cb, node.id, leaf_t, current_max))
            return;
        }
      } else {
        f32 t_left = F32_MAX;
        f32 t_right = F32_MAX;
        const bool hit_left =
            detail::RayIntersectsAabb(origin, inv_dir, current_max, nodes_[node.left].aabb, t_left);
        const bool hit_right = detail::RayIntersectsAabb(origin, inv_dir, current_max,
                                                         nodes_[node.right].aabb, t_right);

        if (hit_left && hit_right) {
          // Push farther child first so the nearer child is popped first.
          if (t_left <= t_right) {
            stack.Push(RayStackEntry{node.right, t_right});
            stack.Push(RayStackEntry{node.left, t_left});
          } else {
            stack.Push(RayStackEntry{node.left, t_left});
            stack.Push(RayStackEntry{node.right, t_right});
          }
        } else if (hit_left) {
          stack.Push(RayStackEntry{node.left, t_left});
        } else if (hit_right) {
          stack.Push(RayStackEntry{node.right, t_right});
        }
      }
    }
  }

  /// Closest ray hit within `max_distance`; equal distances resolve to the smallest id.
  [[nodiscard]] std::optional<RayHit> QueryRayClosest(const glm::vec3 &origin,
                                                      const glm::vec3 &direction,
                                                      f32 max_distance = F32_MAX) const {
    std::optional<RayHit> best;
    f32 limit = max_distance;
    QueryRay(origin, direction, max_distance, [&](u64 id, f32 distance) noexcept {
      if (!best || distance < best->distance || (distance == best->distance && id < best->id)) {
        best = RayHit{id, distance};
        limit = distance;
      }
      // A hit at distance zero must not stop the search: a smaller id may tie.
      return std::max(limit, std::numeric_limits<f32>::denorm_min());
    });
    return best;
  }

  /// Entry whose box is closest to `point` within `max_dist`; distance_sq is 0 inside a box.
  [[nodiscard]] std::optional<NearestHit> QueryNearest(const glm::vec3 &point,
                                                       f32 max_dist = F32_MAX) const {
    if (root_ == kNullNode || !Finite(point) || std::isnan(max_dist) || max_dist < 0.0f)
      return std::nullopt;

    constexpr f32 kMaxSqrt = 1.8446742e19f;
    f32 best_dist_sq = (max_dist >= kMaxSqrt) ? F32_MAX : (max_dist * max_dist);
    const f32 root_dist_sq = PointToAabbDistanceSq(point, nodes_[root_].aabb);
    if (root_dist_sq > best_dist_sq)
      return std::nullopt;

    struct DistStackEntry {
      u32 node;
      f32 dist_sq;
    };

    TraversalStack<DistStackEntry> stack;
    stack.Push(DistStackEntry{root_, root_dist_sq});

    bool found = false;
    u64 best_id = 0u;

    while (!stack.Empty()) {
      const DistStackEntry entry = stack.Pop();
      if (entry.dist_sq > best_dist_sq)
        continue;

      const Node &node = nodes_[entry.node];
      if (node.IsLeaf()) {
        const f32 d_sq = PointToAabbDistanceSq(point, node.tight_aabb);
        if (d_sq < best_dist_sq || (d_sq == best_dist_sq && (!found || node.id < best_id))) {
          best_dist_sq = d_sq;
          best_id = node.id;
          found = true;
        }
      } else {
        const f32 d_left = PointToAabbDistanceSq(point, nodes_[node.left].aabb);
        const f32 d_right = PointToAabbDistanceSq(point, nodes_[node.right].aabb);
        const bool visit_left = d_left <= best_dist_sq;
        const bool visit_right = d_right <= best_dist_sq;

        if (visit_left && visit_right) {
          if (d_left <= d_right) {
            stack.Push(DistStackEntry{node.right, d_right});
            stack.Push(DistStackEntry{node.left, d_left});
          } else {
            stack.Push(DistStackEntry{node.left, d_left});
            stack.Push(DistStackEntry{node.right, d_right});
          }
        } else if (visit_left) {
          stack.Push(DistStackEntry{node.left, d_left});
        } else if (visit_right) {
          stack.Push(DistStackEntry{node.right, d_right});
        }
      }
    }

    if (!found)
      return std::nullopt;
    return NearestHit{.id = best_id, .distance_sq = best_dist_sq};
  }

  /// Structural integrity check for tests and diagnostics. Verifies parent/child symmetry, height
  /// invariants, AABB enclosure, and leaf count parity.
  [[nodiscard]] bool Validate() const {
    if (leaf_count_ != id_to_node_.size())
      return false;
    if (root_ == kNullNode)
      return leaf_count_ == 0u;
    if (nodes_[root_].parent != kNullNode)
      return false;

    std::size_t visited_leaves = 0u;
    TraversalStack<u32> stack;
    stack.Push(root_);

    while (!stack.Empty()) {
      const u32 idx = stack.Pop();
      const Node &node = nodes_[idx];
      if (node.IsLeaf()) {
        if (node.right != kNullNode || node.height != 0)
          return false;
        if (!ContainsAabb(node.aabb, node.tight_aabb))
          return false;
        const auto it = id_to_node_.find(node.id);
        if (it == id_to_node_.end() || it->second != idx)
          return false;
        ++visited_leaves;
      } else {
        if (node.right == kNullNode)
          return false;
        const Node &left = nodes_[node.left];
        const Node &right = nodes_[node.right];
        if (left.parent != idx || right.parent != idx)
          return false;
        const i32 expected_h = 1 + std::max(left.height, right.height);
        if (node.height != expected_h)
          return false;
        if (!ContainsAabb(node.aabb, left.aabb) || !ContainsAabb(node.aabb, right.aabb))
          return false;
        stack.Push(node.left);
        stack.Push(node.right);
      }
    }

    return visited_leaves == leaf_count_;
  }

private:
  enum class PlaneTest : u8 { Outside = 0, Intersect = 1, Inside = 2 };

  template <typename T> struct TraversalStack {
    std::array<T, kTraversalStackCapacity> inline_buf{};
    std::size_t inline_size = 0u;
    std::vector<T> heap_buf;

    [[nodiscard]] bool Empty() const noexcept { return heap_buf.empty() && inline_size == 0u; }

    void Push(const T &val) {
      if (!heap_buf.empty()) {
        heap_buf.push_back(val);
        return;
      }
      if (inline_size < kTraversalStackCapacity) {
        inline_buf[inline_size++] = val;
        return;
      }
      heap_buf.reserve(kTraversalStackCapacity * 2u);
      heap_buf.assign(inline_buf.begin(), inline_buf.end());
      inline_size = 0u;
      heap_buf.push_back(val);
    }

    [[nodiscard]] T Pop() noexcept {
      if (!heap_buf.empty()) {
        const T val = heap_buf.back();
        heap_buf.pop_back();
        return val;
      }
      return inline_buf[--inline_size];
    }
  };

  struct Node {
    Aabb aabb{};
    Aabb tight_aabb{};
    u64 id = 0u;
    u32 parent = kNullNode;
    u32 left = kNullNode;
    u32 right = kNullNode;
    i32 height = -1;

    [[nodiscard]] MOSAIC_INLINE bool IsLeaf() const noexcept { return left == kNullNode; }
  };

  struct InsertCandidate {
    u32 node = kNullNode;
    f64 inherited_cost = 0.0;
    i32 height = 0;
  };

  struct InsertCandidateGreater {
    [[nodiscard]] MOSAIC_INLINE bool operator()(const InsertCandidate &a,
                                                const InsertCandidate &b) const noexcept {
      if (a.inherited_cost != b.inherited_cost)
        return a.inherited_cost > b.inherited_cost;
      return a.height > b.height;
    }
  };

  [[nodiscard]] static MOSAIC_INLINE bool Finite(const glm::vec3 &v) noexcept {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
  }

  [[nodiscard]] static MOSAIC_INLINE bool ValidBounds(const Aabb &b) noexcept {
    return Finite(b.min) && Finite(b.max) && b.min.x <= b.max.x && b.min.y <= b.max.y &&
           b.min.z <= b.max.z;
  }

  [[nodiscard]] static MOSAIC_INLINE Aabb UnionAabb(const Aabb &a, const Aabb &b) noexcept {
    return Aabb{.min = glm::min(a.min, b.min), .max = glm::max(a.max, b.max)};
  }

  [[nodiscard]] static MOSAIC_INLINE f32 ClampFiniteF32(f64 v) noexcept {
    constexpr f64 kMax = static_cast<f64>(F32_MAX);
    return static_cast<f32>(std::clamp(v, -kMax, kMax));
  }

  [[nodiscard]] static MOSAIC_INLINE Aabb ExpandAabb(const Aabb &b, f32 margin) noexcept {
    const f64 m = static_cast<f64>(margin);
    return Aabb{
        .min = {ClampFiniteF32(static_cast<f64>(b.min.x) - m),
                ClampFiniteF32(static_cast<f64>(b.min.y) - m),
                ClampFiniteF32(static_cast<f64>(b.min.z) - m)},
        .max = {ClampFiniteF32(static_cast<f64>(b.max.x) + m),
                ClampFiniteF32(static_cast<f64>(b.max.y) + m),
                ClampFiniteF32(static_cast<f64>(b.max.z) + m)},
    };
  }

  [[nodiscard]] static MOSAIC_INLINE bool ContainsAabb(const Aabb &outer,
                                                       const Aabb &inner) noexcept {
    return outer.min.x <= inner.min.x && outer.min.y <= inner.min.y && outer.min.z <= inner.min.z &&
           outer.max.x >= inner.max.x && outer.max.y >= inner.max.y && outer.max.z >= inner.max.z;
  }

  [[nodiscard]] static MOSAIC_INLINE f64 SurfaceArea(const Aabb &b) noexcept {
    const f64 dx = static_cast<f64>(b.max.x) - static_cast<f64>(b.min.x);
    const f64 dy = static_cast<f64>(b.max.y) - static_cast<f64>(b.min.y);
    const f64 dz = static_cast<f64>(b.max.z) - static_cast<f64>(b.min.z);
    return 2.0 * (dx * dy + dy * dz + dz * dx);
  }

  [[nodiscard]] static MOSAIC_INLINE f32 PointToAabbDistanceSq(const glm::vec3 &p,
                                                               const Aabb &box) noexcept {
    const glm::vec3 clamped = glm::clamp(p, box.min, box.max);
    const glm::vec3 diff = p - clamped;
    return glm::dot(diff, diff);
  }

  [[nodiscard]] static MOSAIC_INLINE PlaneTest
  TestAabbFrustum(const Aabb &box, std::span<const glm::vec4, 6> planes) noexcept {
    bool all_inside = true;
    for (const glm::vec4 &plane : planes) {
      const glm::vec3 p_vertex{
          plane.x >= 0.0f ? box.max.x : box.min.x,
          plane.y >= 0.0f ? box.max.y : box.min.y,
          plane.z >= 0.0f ? box.max.z : box.min.z,
      };
      if (!(plane.x * p_vertex.x + plane.y * p_vertex.y + plane.z * p_vertex.z + plane.w >= 0.0f))
        return PlaneTest::Outside;

      if (all_inside) {
        const glm::vec3 n_vertex{
            plane.x >= 0.0f ? box.min.x : box.max.x,
            plane.y >= 0.0f ? box.min.y : box.max.y,
            plane.z >= 0.0f ? box.min.z : box.max.z,
        };
        if (!(plane.x * n_vertex.x + plane.y * n_vertex.y + plane.z * n_vertex.z + plane.w >= 0.0f))
          all_inside = false;
      }
    }
    return all_inside ? PlaneTest::Inside : PlaneTest::Intersect;
  }

  [[nodiscard]] Aabb MakeFatAabb(const Aabb &bounds, const glm::vec3 &displacement) const noexcept {
    Aabb fat = ExpandAabb(bounds, fat_margin_);
    if (Finite(displacement)) {
      const f64 mult = static_cast<f64>(displacement_multiplier_);
      const f64 dx = static_cast<f64>(displacement.x) * mult;
      const f64 dy = static_cast<f64>(displacement.y) * mult;
      const f64 dz = static_cast<f64>(displacement.z) * mult;
      if (dx < 0.0)
        fat.min.x = ClampFiniteF32(static_cast<f64>(fat.min.x) + dx);
      else
        fat.max.x = ClampFiniteF32(static_cast<f64>(fat.max.x) + dx);
      if (dy < 0.0)
        fat.min.y = ClampFiniteF32(static_cast<f64>(fat.min.y) + dy);
      else
        fat.max.y = ClampFiniteF32(static_cast<f64>(fat.max.y) + dy);
      if (dz < 0.0)
        fat.min.z = ClampFiniteF32(static_cast<f64>(fat.min.z) + dz);
      else
        fat.max.z = ClampFiniteF32(static_cast<f64>(fat.max.z) + dz);
    }
    return fat;
  }

  [[nodiscard]] u32 AllocateNode() {
    if (free_list_ != kNullNode) {
      const u32 idx = free_list_;
      free_list_ = nodes_[idx].parent;
      nodes_[idx] = Node{};
      return idx;
    }
    const u32 idx = static_cast<u32>(nodes_.size());
    nodes_.push_back(Node{});
    return idx;
  }

  void FreeNode(u32 idx) noexcept {
    nodes_[idx].parent = free_list_;
    nodes_[idx].left = kNullNode;
    nodes_[idx].right = kNullNode;
    nodes_[idx].height = -1;
    free_list_ = idx;
  }

  /// Branch-and-bound SAH sibling selection (Erin Catto, GDC 2019).
  [[nodiscard]] u32 FindBestSibling(const Aabb &leaf_aabb) {
    const f64 leaf_sa = SurfaceArea(leaf_aabb);
    u32 best_sibling = root_;
    f64 best_cost = SurfaceArea(UnionAabb(nodes_[root_].aabb, leaf_aabb));

    insert_heap_.clear();
    insert_heap_.push_back(InsertCandidate{root_, 0.0, nodes_[root_].height});

    while (!insert_heap_.empty()) {
      std::pop_heap(insert_heap_.begin(), insert_heap_.end(), InsertCandidateGreater{});
      const InsertCandidate cand = insert_heap_.back();
      insert_heap_.pop_back();

      // Since the min-heap is ordered by (inherited_cost, height), stop once
      // no remaining node can beat best_cost (or break ties to a shorter node).
      const f64 lower_bound = cand.inherited_cost + leaf_sa;
      if (lower_bound > best_cost || (lower_bound == best_cost && nodes_[best_sibling].height == 0))
        break;

      const Node &curr = nodes_[cand.node];
      const f64 direct_cost = SurfaceArea(UnionAabb(curr.aabb, leaf_aabb));
      const f64 total_cost = direct_cost + cand.inherited_cost;
      if (total_cost < best_cost ||
          (total_cost == best_cost && curr.height < nodes_[best_sibling].height)) {
        best_cost = total_cost;
        best_sibling = cand.node;
      }

      if (!curr.IsLeaf()) {
        const f64 delta = direct_cost - SurfaceArea(curr.aabb);
        const f64 child_inherited = cand.inherited_cost + delta;
        const f64 child_lb = child_inherited + leaf_sa;
        if (child_lb < best_cost || (child_lb == best_cost && nodes_[best_sibling].height > 0)) {
          insert_heap_.push_back(
              InsertCandidate{curr.left, child_inherited, nodes_[curr.left].height});
          std::push_heap(insert_heap_.begin(), insert_heap_.end(), InsertCandidateGreater{});
          insert_heap_.push_back(
              InsertCandidate{curr.right, child_inherited, nodes_[curr.right].height});
          std::push_heap(insert_heap_.begin(), insert_heap_.end(), InsertCandidateGreater{});
        }
      }
    }

    return best_sibling;
  }

  void InsertLeaf(u32 leaf) {
    if (root_ == kNullNode) {
      root_ = leaf;
      nodes_[leaf].parent = kNullNode;
      return;
    }

    const Aabb leaf_aabb = nodes_[leaf].aabb;
    const u32 sibling = FindBestSibling(leaf_aabb);

    const u32 old_parent = nodes_[sibling].parent;
    const u32 new_parent = AllocateNode();
    nodes_[new_parent].parent = old_parent;
    nodes_[new_parent].aabb = UnionAabb(leaf_aabb, nodes_[sibling].aabb);
    nodes_[new_parent].height = nodes_[sibling].height + 1;
    nodes_[new_parent].left = sibling;
    nodes_[new_parent].right = leaf;

    nodes_[sibling].parent = new_parent;
    nodes_[leaf].parent = new_parent;

    if (old_parent != kNullNode) {
      if (nodes_[old_parent].left == sibling)
        nodes_[old_parent].left = new_parent;
      else
        nodes_[old_parent].right = new_parent;
    } else {
      root_ = new_parent;
    }

    RefitAndBalance(nodes_[leaf].parent);
  }

  void RemoveLeaf(u32 leaf) noexcept {
    if (leaf == root_) {
      root_ = kNullNode;
      return;
    }

    const u32 parent = nodes_[leaf].parent;
    const u32 grand_parent = nodes_[parent].parent;
    const u32 sibling = (nodes_[parent].left == leaf) ? nodes_[parent].right : nodes_[parent].left;

    if (grand_parent != kNullNode) {
      if (nodes_[grand_parent].left == parent)
        nodes_[grand_parent].left = sibling;
      else
        nodes_[grand_parent].right = sibling;
      nodes_[sibling].parent = grand_parent;
      FreeNode(parent);
      RefitAndBalance(grand_parent);
    } else {
      root_ = sibling;
      nodes_[sibling].parent = kNullNode;
      FreeNode(parent);
    }
  }

  void RefitAndBalance(u32 index) noexcept {
    while (index != kNullNode) {
      index = Balance(index);

      const u32 left = nodes_[index].left;
      const u32 right = nodes_[index].right;
      nodes_[index].height = 1 + std::max(nodes_[left].height, nodes_[right].height);
      nodes_[index].aabb = UnionAabb(nodes_[left].aabb, nodes_[right].aabb);

      index = nodes_[index].parent;
    }
  }

  /// Performs AVL height-balancing rotations when |balance| > 1 (recursively rebalancing the
  /// demoted child so height stays O(log N)), and otherwise applies a single surface-area-reducing
  /// grandchild rotation when it keeps the node height-balanced.
  [[nodiscard]] u32 Balance(u32 iA) noexcept {
    Node &A = nodes_[iA];
    if (A.IsLeaf() || A.height < 2)
      return iA;

    const u32 iB = A.left;
    const u32 iC = A.right;
    Node &B = nodes_[iB];
    Node &C = nodes_[iC];

    const i32 balance = C.height - B.height;

    // Rotate C up when right subtree is taller by more than 1.
    if (balance > 1) {
      const u32 iF = C.left;
      const u32 iG = C.right;
      Node &F = nodes_[iF];
      Node &G = nodes_[iG];

      C.left = iA;
      C.parent = A.parent;
      A.parent = iC;

      if (C.parent != kNullNode) {
        if (nodes_[C.parent].left == iA)
          nodes_[C.parent].left = iC;
        else
          nodes_[C.parent].right = iC;
      } else {
        root_ = iC;
      }

      if (F.height > G.height) {
        C.right = iF;
        A.right = iG;
        G.parent = iA;
        A.aabb = UnionAabb(B.aabb, G.aabb);
        A.height = 1 + std::max(B.height, G.height);
      } else {
        C.right = iG;
        A.right = iF;
        F.parent = iA;
        A.aabb = UnionAabb(B.aabb, F.aabb);
        A.height = 1 + std::max(B.height, F.height);
      }

      const u32 balanced_a = Balance(iA);
      Node &C_after = nodes_[iC];
      C_after.left = balanced_a;
      nodes_[balanced_a].parent = iC;
      const Node &c_left = nodes_[C_after.left];
      const Node &c_right = nodes_[C_after.right];
      C_after.aabb = UnionAabb(c_left.aabb, c_right.aabb);
      C_after.height = 1 + std::max(c_left.height, c_right.height);
      if (std::abs(c_right.height - c_left.height) > 1)
        return Balance(iC);
      return iC;
    }

    // Rotate B up when left subtree is taller by more than 1.
    if (balance < -1) {
      const u32 iD = B.left;
      const u32 iE = B.right;
      Node &D = nodes_[iD];
      Node &E = nodes_[iE];

      B.left = iA;
      B.parent = A.parent;
      A.parent = iB;

      if (B.parent != kNullNode) {
        if (nodes_[B.parent].left == iA)
          nodes_[B.parent].left = iB;
        else
          nodes_[B.parent].right = iB;
      } else {
        root_ = iB;
      }

      if (D.height > E.height) {
        B.right = iD;
        A.left = iE;
        E.parent = iA;
        A.aabb = UnionAabb(C.aabb, E.aabb);
        A.height = 1 + std::max(C.height, E.height);
      } else {
        B.right = iE;
        A.left = iD;
        D.parent = iA;
        A.aabb = UnionAabb(C.aabb, D.aabb);
        A.height = 1 + std::max(C.height, D.height);
      }

      const u32 balanced_a = Balance(iA);
      Node &B_after = nodes_[iB];
      B_after.left = balanced_a;
      nodes_[balanced_a].parent = iB;
      const Node &b_left = nodes_[B_after.left];
      const Node &b_right = nodes_[B_after.right];
      B_after.aabb = UnionAabb(b_left.aabb, b_right.aabb);
      B_after.height = 1 + std::max(b_left.height, b_right.height);
      if (std::abs(b_right.height - b_left.height) > 1)
        return Balance(iB);
      return iB;
    }

    // Height-balanced: check if a grandchild swap strictly lowers SAH while
    // preserving |balance| <= 1.
    f64 best_gain = 1e-5;
    int best_swap = 0;

    if (!C.IsLeaf()) {
      const f64 sa_c = SurfaceArea(C.aabb);
      const Node &F = nodes_[C.left];
      const Node &G = nodes_[C.right];

      const i32 h_bg = 1 + std::max(B.height, G.height);
      if (std::abs(h_bg - F.height) <= 1) {
        const f64 gain = sa_c - SurfaceArea(UnionAabb(B.aabb, G.aabb));
        if (gain > best_gain) {
          best_gain = gain;
          best_swap = 1; // Swap B <-> C.left (F)
        }
      }

      const i32 h_bf = 1 + std::max(B.height, F.height);
      if (std::abs(h_bf - G.height) <= 1) {
        const f64 gain = sa_c - SurfaceArea(UnionAabb(B.aabb, F.aabb));
        if (gain > best_gain) {
          best_gain = gain;
          best_swap = 2; // Swap B <-> C.right (G)
        }
      }
    }

    if (!B.IsLeaf()) {
      const f64 sa_b = SurfaceArea(B.aabb);
      const Node &D = nodes_[B.left];
      const Node &E = nodes_[B.right];

      const i32 h_ce = 1 + std::max(C.height, E.height);
      if (std::abs(h_ce - D.height) <= 1) {
        const f64 gain = sa_b - SurfaceArea(UnionAabb(C.aabb, E.aabb));
        if (gain > best_gain) {
          best_gain = gain;
          best_swap = 3; // Swap C <-> B.left (D)
        }
      }

      const i32 h_cd = 1 + std::max(C.height, D.height);
      if (std::abs(h_cd - E.height) <= 1) {
        const f64 gain = sa_b - SurfaceArea(UnionAabb(C.aabb, D.aabb));
        if (gain > best_gain) {
          best_gain = gain;
          best_swap = 4; // Swap C <-> B.right (E)
        }
      }
    }

    if (best_swap == 1) {
      const u32 iF = C.left;
      A.left = iF;
      nodes_[iF].parent = iA;
      C.left = iB;
      B.parent = iC;
      C.aabb = UnionAabb(B.aabb, nodes_[C.right].aabb);
      C.height = 1 + std::max(B.height, nodes_[C.right].height);
    } else if (best_swap == 2) {
      const u32 iG = C.right;
      A.left = iG;
      nodes_[iG].parent = iA;
      C.right = iB;
      B.parent = iC;
      C.aabb = UnionAabb(nodes_[C.left].aabb, B.aabb);
      C.height = 1 + std::max(nodes_[C.left].height, B.height);
    } else if (best_swap == 3) {
      const u32 iD = B.left;
      A.right = iD;
      nodes_[iD].parent = iA;
      B.left = iC;
      C.parent = iB;
      B.aabb = UnionAabb(C.aabb, nodes_[B.right].aabb);
      B.height = 1 + std::max(C.height, nodes_[B.right].height);
    } else if (best_swap == 4) {
      const u32 iE = B.right;
      A.right = iE;
      nodes_[iE].parent = iA;
      B.right = iC;
      C.parent = iB;
      B.aabb = UnionAabb(nodes_[B.left].aabb, C.aabb);
      B.height = 1 + std::max(nodes_[B.left].height, C.height);
    }

    return iA;
  }

  f32 fat_margin_ = 0.2f;
  f32 displacement_multiplier_ = 2.0f;

  std::vector<Node> nodes_;
  std::unordered_map<u64, u32> id_to_node_;
  std::vector<InsertCandidate> insert_heap_;
  u32 root_ = kNullNode;
  u32 free_list_ = kNullNode;
  std::size_t leaf_count_ = 0u;
  u64 reinsert_count_ = 0u;
};

using Bvh3D = DynamicBvh;

} // namespace mosaic::spatial
