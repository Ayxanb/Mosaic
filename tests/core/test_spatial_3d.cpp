#include <doctest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <thread>
#include <vector>

#include <mosaic/core/jobsystem.hpp>
#include <mosaic/spatial/spatial_hash_3d.hpp>

using namespace mosaic;
using mosaic::spatial::RayHit;
using mosaic::spatial::SpatialHash3D;
using mosaic::spatial::SpatialHash3DConfig;
using mosaic::spatial::SpatialQueryScratch;
using mosaic::world::AABB;

namespace {

AABB BoxFromCenter(glm::vec3 c, glm::vec3 half_extents) {
  return AABB{.min = c - half_extents, .max = c + half_extents};
}

/* Appends every id a query reports. */
auto Collect(std::vector<u64> &out) {
  return [&out](u64 id) { out.push_back(id); };
}

/* Ray hits sorted by (distance, id). */
template <typename Index>
std::vector<RayHit> SortedRayHits(const Index &index, glm::vec3 origin, glm::vec3 direction,
                                  f32 max_distance) {
  std::vector<RayHit> hits;
  index.QueryRay(origin, direction, max_distance,
                 [&](u64 id, f32 distance) { hits.push_back(RayHit{id, distance}); });
  std::sort(hits.begin(), hits.end(), [](const RayHit &a, const RayHit &b) {
    return a.distance != b.distance ? a.distance < b.distance : a.id < b.id;
  });
  return hits;
}

} /* namespace */

TEST_CASE("SpatialHash3D insert, update, remove, and slot recycling") {
  SpatialHash3D hash(SpatialHash3DConfig{.cell_size = 4.0f});

  hash.Insert(10u, BoxFromCenter({1.0f, 1.0f, 1.0f}, {0.5f, 0.5f, 0.5f}));
  hash.Insert(20u, BoxFromCenter({1.0f, 10.0f, 1.0f}, {0.5f, 0.5f, 0.5f}));
  CHECK(hash.Count() == 2u);
  CHECK(hash.Contains(10u));
  CHECK(hash.Contains(20u));

  /* Same-cell update fast path keeps entry count and cell count stable. */
  CHECK(hash.Update(10u, BoxFromCenter({1.5f, 1.5f, 1.5f}, {0.5f, 0.5f, 0.5f})));
  const auto stored = hash.Bounds(10u);
  REQUIRE(stored.has_value());
  CHECK(stored->Center().x == doctest::Approx(1.5f));

  /* Cross-cell migration into negative coordinates moves the entry cleanly. */
  CHECK(hash.Update(10u, BoxFromCenter({-10.0f, -6.0f, -10.0f}, {0.5f, 0.5f, 0.5f})));
  std::vector<u64> hits;
  hash.QueryAabb(BoxFromCenter({1.5f, 1.5f, 1.5f}, {1.0f, 1.0f, 1.0f}), Collect(hits));
  CHECK(hits.empty());

  hash.QueryAabb(BoxFromCenter({-10.0f, -6.0f, -10.0f}, {1.0f, 1.0f, 1.0f}), Collect(hits));
  REQUIRE(hits.size() == 1u);
  CHECK(hits[0] == 10u);

  /* Remove prunes empty cells and recycles slots on subsequent insert. */
  CHECK(hash.Remove(10u));
  CHECK_FALSE(hash.Remove(10u));
  CHECK_FALSE(hash.Contains(10u));
  CHECK(hash.Count() == 1u);

  hash.Insert(30u, BoxFromCenter({-10.0f, -6.0f, -10.0f}, {0.5f, 0.5f, 0.5f}));
  CHECK(hash.Count() == 2u);
  hits.clear();
  hash.QueryAabb(BoxFromCenter({-10.0f, -6.0f, -10.0f}, {1.0f, 1.0f, 1.0f}), Collect(hits));
  REQUIRE(hits.size() == 1u);
  CHECK(hits[0] == 30u);

  hash.Clear();
  CHECK(hash.Count() == 0u);
  CHECK(hash.ActiveCellCount() == 0u);
}

TEST_CASE("SpatialHash3D distinguishes multi-story 3D volumes and deduplicates "
          "multi-cell entries") {
  SpatialHash3D hash(SpatialHash3DConfig{.cell_size = 4.0f});

  /* Stacked floors at identical (x, z) but distinct y elevations. */
  hash.Insert(1u, BoxFromCenter({4.0f, 1.0f, 4.0f}, {1.5f, 0.5f, 1.5f})); /* straddles 4 XZ cells */
  hash.Insert(2u, BoxFromCenter({4.0f, 7.0f, 4.0f}, {1.5f, 0.5f, 1.5f})); /* floor 2 */
  hash.Insert(3u, BoxFromCenter({4.0f, 14.0f, 4.0f}, {1.5f, 0.5f, 1.5f})); /* floor 3 */

  SpatialQueryScratch scratch;
  std::vector<u64> hits;

  /* Query strictly on floor 2: must return only id 2 once (no duplicates). */
  hash.QueryAabb(AABB{.min = {0.0f, 5.5f, 0.0f}, .max = {8.0f, 8.5f, 8.0f}}, Collect(hits),
                 scratch);
  REQUIRE(hits.size() == 1u);
  CHECK(hits[0] == 2u);

  /* Stateless sphere query around floor 1 excludes floor 2 and deduplicates. */
  hits.clear();
  hash.QuerySphere({4.0f, 1.0f, 4.0f}, 3.0f, Collect(hits));
  REQUIRE(hits.size() == 1u);
  CHECK(hits[0] == 1u);
}

TEST_CASE("SpatialHash3D frustum query rejects outside entries and "
          "keeps straddling ones") {
  SpatialHash3D hash(SpatialHash3DConfig{.cell_size = 4.0f});

  /* Place objects along X from -20 to +20. */
  hash.Insert(1u, BoxFromCenter({-15.0f, 0.0f, 0.0f}, {0.5f, 0.5f, 0.5f}));
  hash.Insert(2u, BoxFromCenter({0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}));
  hash.Insert(3u, BoxFromCenter({5.0f, 0.0f, 0.0f}, {0.5f, 0.5f, 0.5f}));
  hash.Insert(4u, BoxFromCenter({20.0f, 0.0f, 0.0f}, {0.5f, 0.5f, 0.5f}));

  /* 6-plane box frustum covering x in [-0.5, 10], y in [-5, 5], z in [-5, 5].
   */
  const std::array<glm::vec4, 6> planes = {
      glm::vec4{1.0f, 0.0f, 0.0f, 0.5f},   /* x >= -0.5 */
      glm::vec4{-1.0f, 0.0f, 0.0f, 10.0f}, /* x <= 10.0 */
      glm::vec4{0.0f, 1.0f, 0.0f, 5.0f},   /* y >= -5.0 */
      glm::vec4{0.0f, -1.0f, 0.0f, 5.0f},  /* y <= 5.0 */
      glm::vec4{0.0f, 0.0f, 1.0f, 5.0f},   /* z >= -5.0 */
      glm::vec4{0.0f, 0.0f, -1.0f, 5.0f},  /* z <= 5.0 */
  };

  SpatialQueryScratch scratch;
  std::vector<u64> hits;
  hash.QueryFrustum(planes, Collect(hits));
  std::sort(hits.begin(), hits.end());
  REQUIRE(hits.size() == 2u);
  CHECK(hits[0] == 2u);
  CHECK(hits[1] == 3u);
}

TEST_CASE("SpatialHash3D 3D ray-DDA finds ordered hits and terminates early on "
          "closest hit") {
  SpatialHash3D hash(SpatialHash3DConfig{.cell_size = 4.0f});

  hash.Insert(101u, BoxFromCenter({5.0f, 5.0f, 5.0f}, {0.5f, 0.5f, 0.5f}));
  hash.Insert(102u, BoxFromCenter({10.0f, 10.0f, 10.0f}, {0.5f, 0.5f, 0.5f}));
  hash.Insert(103u, BoxFromCenter({15.0f, 15.0f, 15.0f}, {0.5f, 0.5f, 0.5f}));
  hash.Insert(104u, BoxFromCenter({5.0f, 20.0f, 5.0f}, {0.5f, 0.5f, 0.5f})); /* off-ray */

  /* Diagonal ray with F32_MAX distance must clamp safely and hit 101, 102, 103
   * in order. */
  const glm::vec3 origin{0.0f};
  const glm::vec3 diagonal{1.0f, 1.0f, 1.0f};
  const std::vector<RayHit> hits = SortedRayHits(hash, origin, diagonal, F32_MAX);
  REQUIRE(hits.size() == 3u);
  CHECK(hits[0].id == 101u);
  CHECK(hits[1].id == 102u);
  CHECK(hits[2].id == 103u);
  CHECK(hits[0].distance < hits[1].distance);
  CHECK(hits[1].distance < hits[2].distance);

  /* Closest hit query matches the first diagonal hit. */
  const auto closest = hash.QueryRayClosest(origin, diagonal);
  REQUIRE(closest.has_value());
  CHECK(closest->id == 101u);
  CHECK(closest->distance == doctest::Approx(hits[0].distance));

  /* Negative axis-aligned ray hits 104 vertically along -Y. */
  const auto down = hash.QueryRayClosest({5.0f, 30.0f, 5.0f}, {0.0f, -1.0f, 0.0f}, 50.0f);
  REQUIRE(down.has_value());
  CHECK(down->id == 104u);
  CHECK(down->distance == doctest::Approx(9.5f));

  /* Degenerate zero-direction ray fails gracefully. */
  CHECK_FALSE(hash.QueryRayClosest(origin, glm::vec3{0.0f}).has_value());
}

TEST_CASE("SpatialHash3D supports concurrent parallel const queries safely") {
  SpatialHash3D hash(SpatialHash3DConfig{.cell_size = 4.0f});
  for (u32 i = 0u; i < 400u; ++i) {
    const f32 x = static_cast<f32>(i % 20u) * 2.0f;
    const f32 y = static_cast<f32>((i / 20u) % 5u) * 3.0f;
    const f32 z = static_cast<f32>(i / 100u) * 4.0f;
    hash.Insert(static_cast<u64>(i + 1u), BoxFromCenter({x, y, z}, {0.4f, 0.4f, 0.4f}));
  }

  std::atomic<u32> matched{0u};
  jobsystem::ParallelFor(0u, 400u, 16u, [&](u32 i) {
    const f32 x = static_cast<f32>(i % 20u) * 2.0f;
    const f32 y = static_cast<f32>((i / 20u) % 5u) * 3.0f;
    const f32 z = static_cast<f32>(i / 100u) * 4.0f;
    SpatialQueryScratch scratch;
    std::vector<u64> out;
    hash.QuerySphere({x, y, z}, 0.5f, Collect(out), scratch);
    if (std::ranges::find(out, static_cast<u64>(i + 1u)) != out.end())
      matched.fetch_add(1u, std::memory_order_relaxed);
  });

  CHECK(matched.load() == 400u);
}

#include <cmath>
#include <limits>
#include <random>
#include <span>

#include <mosaic/spatial/bvh.hpp>

namespace {

using mosaic::spatial::Aabb;
using mosaic::spatial::DynamicBvh;
using mosaic::spatial::DynamicBvhConfig;
using mosaic::spatial::NearestHit;

f32 BrutePointToAabbDistSq(const glm::vec3 &p, const Aabb &box) {
  const glm::vec3 c = glm::clamp(p, box.min, box.max);
  const glm::vec3 d = p - c;
  return glm::dot(d, d);
}

bool BruteFrustumIntersectsAabb(const Aabb &box, std::span<const glm::vec4, 6> planes) {
  for (const glm::vec4 &plane : planes) {
    const glm::vec3 p_vertex{
        plane.x >= 0.0f ? box.max.x : box.min.x,
        plane.y >= 0.0f ? box.max.y : box.min.y,
        plane.z >= 0.0f ? box.max.z : box.min.z,
    };
    if (plane.x * p_vertex.x + plane.y * p_vertex.y + plane.z * p_vertex.z + plane.w < 0.0f)
      return false;
  }
  return true;
}

bool BruteRayIntersectsAabb(const glm::vec3 &origin, const glm::vec3 &dir, f32 max_dist,
                            const Aabb &box, f32 &out_t) {
  const f32 len_sq = glm::dot(dir, dir);
  if (len_sq <= 1e-12f || max_dist < 0.0f)
    return false;
  const glm::vec3 unit_dir = dir * (1.0f / std::sqrt(len_sq));
  f32 tmin = 0.0f;
  f32 tmax = max_dist;
  for (int a = 0; a < 3; ++a) {
    if (std::abs(unit_dir[a]) <= 1e-8f) {
      if (origin[a] < box.min[a] || origin[a] > box.max[a])
        return false;
    } else {
      const f32 inv_d = 1.0f / unit_dir[a];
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
  out_t = tmin;
  return true;
}

std::array<glm::vec4, 6> ExtractFrustumPlanes(const glm::mat4 &vp) {
  const glm::vec4 row0{vp[0][0], vp[1][0], vp[2][0], vp[3][0]};
  const glm::vec4 row1{vp[0][1], vp[1][1], vp[2][1], vp[3][1]};
  const glm::vec4 row2{vp[0][2], vp[1][2], vp[2][2], vp[3][2]};
  const glm::vec4 row3{vp[0][3], vp[1][3], vp[2][3], vp[3][3]};

  std::array<glm::vec4, 6> planes = {
      row3 + row0, /* Left */
      row3 - row0, /* Right */
      row3 + row1, /* Bottom */
      row3 - row1, /* Top */
      row2,        /* Near (0..1 depth) */
      row3 - row2, /* Far */
  };
  for (glm::vec4 &p : planes) {
    const f32 len = glm::length(glm::vec3(p));
    if (len > 1e-6f)
      p /= len;
  }
  return planes;
}

} /* namespace */

TEST_CASE("DynamicBvh insert, update, remove, re-insert, and fat-AABB stability") {
  DynamicBvh bvh(DynamicBvhConfig{.fat_margin = 0.5f, .displacement_multiplier = 2.0f});

  bvh.Insert(1u, BoxFromCenter({0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}));
  bvh.Insert(2u, BoxFromCenter({10.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}));
  bvh.Insert(3u, BoxFromCenter({0.0f, 10.0f, 0.0f}, {1.0f, 1.0f, 1.0f}));
  CHECK(bvh.Count() == 3u);
  CHECK_FALSE(bvh.Empty());
  CHECK(bvh.Contains(1u));
  CHECK(bvh.Contains(2u));
  CHECK(bvh.Contains(3u));
  CHECK_FALSE(bvh.Contains(99u));
  CHECK(bvh.Validate());

  const auto b1 = bvh.Bounds(1u);
  REQUIRE(b1.has_value());
  CHECK(b1->Center().x == doctest::Approx(0.0f));

  /* Small movements inside the 0.5 fat margin must update tight bounds with zero tree churn. */
  CHECK(bvh.Update(1u, BoxFromCenter({0.2f, -0.1f, 0.15f}, {1.0f, 1.0f, 1.0f})));
  CHECK(bvh.Update(1u, BoxFromCenter({0.4f, 0.2f, -0.2f}, {1.0f, 1.0f, 1.0f})));
  CHECK(bvh.ReinsertCount() == 0u);
  CHECK(bvh.Validate());

  const auto b1_moved = bvh.Bounds(1u);
  REQUIRE(b1_moved.has_value());
  CHECK(b1_moved->Center().x == doctest::Approx(0.4f));

  /* Large movement exits fat AABB and triggers predictive re-insertion. */
  const glm::vec3 disp{4.0f, 0.0f, 0.0f};
  CHECK(bvh.Update(1u, BoxFromCenter({4.4f, 0.2f, -0.2f}, {1.0f, 1.0f, 1.0f}), disp));
  CHECK(bvh.ReinsertCount() == 1u);
  CHECK(bvh.Validate());

  /* Subsequent steps along the predicted displacement stay inside the expanded fat AABB. */
  CHECK(bvh.Update(1u, BoxFromCenter({6.4f, 0.2f, -0.2f}, {1.0f, 1.0f, 1.0f}), disp));
  CHECK(bvh.Update(1u, BoxFromCenter({8.4f, 0.2f, -0.2f}, {1.0f, 1.0f, 1.0f}), disp));
  CHECK(bvh.ReinsertCount() == 1u);

  /* Duplicate Insert updates existing entity rather than adding a duplicate leaf. */
  bvh.Insert(2u, BoxFromCenter({-20.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}));
  CHECK(bvh.Count() == 3u);
  CHECK(bvh.Bounds(2u)->Center().x == doctest::Approx(-20.0f));
  CHECK(bvh.Validate());

  /* Remove, verify absence, and re-insert to exercise node pool free-list recycling. */
  CHECK(bvh.Remove(2u));
  CHECK_FALSE(bvh.Remove(2u));
  CHECK_FALSE(bvh.Contains(2u));
  CHECK_FALSE(bvh.Bounds(2u).has_value());
  CHECK(bvh.Count() == 2u);
  CHECK(bvh.Validate());

  bvh.Insert(4u, BoxFromCenter({-20.0f, 5.0f, 0.0f}, {0.5f, 0.5f, 0.5f}));
  CHECK(bvh.Count() == 3u);
  CHECK(bvh.Contains(4u));
  CHECK(bvh.Validate());

  bvh.Clear();
  CHECK(bvh.Empty());
  CHECK(bvh.Count() == 0u);
  CHECK(bvh.Height() == 0);
  CHECK(bvh.Validate());
}

TEST_CASE("DynamicBvh degenerate cases: empty tree, single node, coincident AABBs, axis rays") {
  DynamicBvh bvh;
  CHECK(bvh.Empty());
  CHECK(bvh.Height() == 0);
  CHECK(bvh.Validate());

  /* Empty tree queries produce zero results cleanly. */
  u32 count = 0u;
  bvh.QueryAabb(BoxFromCenter({0.0f, 0.0f, 0.0f}, {10.0f, 10.0f, 10.0f}), [&](u64) { ++count; });
  bvh.QuerySphere({0.0f, 0.0f, 0.0f}, 10.0f, [&](u64) { ++count; });
  const std::array<glm::vec4, 6> unit_frustum = {
      glm::vec4{1.0f, 0.0f, 0.0f, 10.0f}, glm::vec4{-1.0f, 0.0f, 0.0f, 10.0f},
      glm::vec4{0.0f, 1.0f, 0.0f, 10.0f}, glm::vec4{0.0f, -1.0f, 0.0f, 10.0f},
      glm::vec4{0.0f, 0.0f, 1.0f, 10.0f}, glm::vec4{0.0f, 0.0f, -1.0f, 10.0f},
  };
  bvh.QueryFrustum(unit_frustum, [&](u64) { ++count; });
  bvh.QueryRay({0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, 100.0f, [&](u64, f32) { ++count; });
  CHECK(count == 0u);
  CHECK_FALSE(bvh.QueryNearest({0.0f, 0.0f, 0.0f}, 100.0f).has_value());
  CHECK_FALSE(bvh.Remove(1u));
  CHECK_FALSE(bvh.Update(1u, BoxFromCenter({0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f})));

  /* Invalid bounds (inverted or NaN) are rejected safely. */
  const f32 nan_v = std::numeric_limits<f32>::quiet_NaN();
  bvh.Insert(1u, Aabb{.min = {2.0f, 0.0f, 0.0f}, .max = {1.0f, 1.0f, 1.0f}});
  bvh.Insert(2u, Aabb{.min = {nan_v, 0.0f, 0.0f}, .max = {1.0f, 1.0f, 1.0f}});
  CHECK(bvh.Empty());

  /* Single-node tree: all queries and inside-box raycast (t == 0). */
  bvh.Insert(42u, BoxFromCenter({5.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}));
  CHECK(bvh.Count() == 1u);
  CHECK(bvh.Height() == 0);
  CHECK(bvh.Validate());

  std::vector<u64> hits;
  bvh.QueryAabb(BoxFromCenter({5.5f, 0.0f, 0.0f}, {0.2f, 0.2f, 0.2f}),
                [&](u64 id) { hits.push_back(id); });
  REQUIRE(hits.size() == 1u);
  CHECK(hits[0] == 42u);

  /* Axis-aligned rays with zero components along all 6 cardinal directions. */
  const std::array<std::pair<glm::vec3, glm::vec3>, 6> cardinal_rays = {{
      {{0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}},
      {{10.0f, 0.0f, 0.0f}, {-1.0f, 0.0f, 0.0f}},
      {{5.0f, -5.0f, 0.0f}, {0.0f, 1.0f, 0.0f}},
      {{5.0f, 5.0f, 0.0f}, {0.0f, -1.0f, 0.0f}},
      {{5.0f, 0.0f, -5.0f}, {0.0f, 0.0f, 1.0f}},
      {{5.0f, 0.0f, 5.0f}, {0.0f, 0.0f, -1.0f}},
  }};
  for (const auto &[origin, dir] : cardinal_rays) {
    u64 hit_id = 0u;
    f32 hit_t = -1.0f;
    bvh.QueryRay(origin, dir, 20.0f, [&](u64 id, f32 t) -> f32 {
      hit_id = id;
      hit_t = t;
      return t;
    });
    CHECK(hit_id == 42u);
    CHECK(hit_t == doctest::Approx(4.0f));
  }

  /* Ray originating inside the box reports t == 0. */
  f32 inside_t = -1.0f;
  bvh.QueryRay({5.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, 10.0f, [&](u64 id, f32 t) {
    CHECK(id == 42u);
    inside_t = t;
  });
  CHECK(inside_t == doctest::Approx(0.0f));

  /* Degenerate zero-direction and negative max_dist rays return no hits. */
  u32 deg_hits = 0u;
  bvh.QueryRay({0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, 100.0f, [&](u64, f32) { ++deg_hits; });
  bvh.QueryRay({0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, -1.0f, [&](u64, f32) { ++deg_hits; });
  bvh.QueryRay({0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, nan_v, [&](u64, f32) { ++deg_hits; });
  CHECK(deg_hits == 0u);

  /* Remove the sole root node and verify empty tree. */
  CHECK(bvh.Remove(42u));
  CHECK(bvh.Empty());
  CHECK(bvh.Validate());

  /* 64 coincident AABBs: tree stays balanced, all 64 returned, nearest breaks ties by id. */
  const Aabb same_box = BoxFromCenter({3.0f, 4.0f, 5.0f}, {0.5f, 0.5f, 0.5f});
  for (u64 id = 100u; id < 164u; ++id)
    bvh.Insert(id, same_box);

  CHECK(bvh.Count() == 64u);
  CHECK(bvh.Height() <= 10);
  CHECK(bvh.Validate());

  u32 aabb_hits = 0u;
  bvh.QueryAabb(same_box, [&](u64) { ++aabb_hits; });
  CHECK(aabb_hits == 64u);

  /* Bool callback early-out stops after 5 visits. */
  u32 early_hits = 0u;
  bvh.QueryAabb(same_box, [&](u64) -> bool {
    ++early_hits;
    return early_hits < 5u;
  });
  CHECK(early_hits == 5u);

  const auto nearest = bvh.QueryNearest({3.0f, 4.0f, 5.0f}, 10.0f);
  REQUIRE(nearest.has_value());
  CHECK(nearest->id == 100u);
  CHECK(nearest->distance_sq == doctest::Approx(0.0f));
}

TEST_CASE("DynamicBvh 10,000-entity dynamic stress test with brute-force parity") {
  constexpr u32 kEntityCount = 10000u;
  std::mt19937 rng(0x5EED1000u);
  std::uniform_real_distribution<f32> pos_dist(-500.0f, 500.0f);
  std::uniform_real_distribution<f32> half_dist(0.25f, 4.0f);
  std::uniform_real_distribution<f32> jitter_dist(-0.05f, 0.05f);
  std::uniform_real_distribution<f32> move_dist(-20.0f, 20.0f);

  DynamicBvh bvh(DynamicBvhConfig{.fat_margin = 0.25f, .displacement_multiplier = 2.0f});
  bvh.Reserve(kEntityCount);

  struct EntityState {
    u64 id;
    Aabb box;
  };
  std::vector<EntityState> entities;
  entities.reserve(kEntityCount);

  for (u32 i = 0u; i < kEntityCount; ++i) {
    const u64 id = static_cast<u64>(i + 1u);
    const glm::vec3 c{pos_dist(rng), pos_dist(rng), pos_dist(rng)};
    const glm::vec3 h{half_dist(rng), half_dist(rng), half_dist(rng)};
    const Aabb box = BoxFromCenter(c, h);
    entities.push_back(EntityState{id, box});
    bvh.Insert(id, box);
  }

  CHECK(bvh.Count() == kEntityCount);
  CHECK(bvh.Validate());
  /* AVL + SAH rotations keep a 10k-leaf tree shallow (theoretical AVL max is ~19). */
  CHECK(bvh.Height() <= 24);

  /* Phase A: 2,000 small jitter updates within fat_margin cause zero re-insertions. */
  for (u32 i = 0u; i < 2000u; ++i) {
    const glm::vec3 delta{jitter_dist(rng), jitter_dist(rng), jitter_dist(rng)};
    entities[i].box.min += delta;
    entities[i].box.max += delta;
    CHECK(bvh.Update(entities[i].id, entities[i].box, delta));
  }
  CHECK(bvh.ReinsertCount() == 0u);
  CHECK(bvh.Validate());

  /* Phase B: 3,000 large dynamic moves + 1,000 removals + 1,000 fresh inserts. */
  for (u32 i = 2000u; i < 5000u; ++i) {
    const glm::vec3 delta{move_dist(rng), move_dist(rng), move_dist(rng)};
    entities[i].box.min += delta;
    entities[i].box.max += delta;
    CHECK(bvh.Update(entities[i].id, entities[i].box, delta));
  }
  CHECK(bvh.ReinsertCount() > 0u);

  for (u32 i = 0u; i < 1000u; ++i) {
    CHECK(bvh.Remove(entities[i].id));
    const u64 new_id = static_cast<u64>(kEntityCount + i + 1u);
    const glm::vec3 c{pos_dist(rng), pos_dist(rng), pos_dist(rng)};
    const glm::vec3 h{half_dist(rng), half_dist(rng), half_dist(rng)};
    const Aabb box = BoxFromCenter(c, h);
    entities[i] = EntityState{new_id, box};
    bvh.Insert(new_id, box);
  }

  CHECK(bvh.Count() == kEntityCount);
  CHECK(bvh.Validate());
  CHECK(bvh.Height() <= 26);

  /* Parity 1: 20 random AABB queries vs brute-force ground truth. */
  std::vector<u64> bvh_ids;
  std::vector<u64> brute_ids;
  for (int q = 0; q < 20; ++q) {
    const glm::vec3 c{pos_dist(rng), pos_dist(rng), pos_dist(rng)};
    const f32 r = (q < 10) ? 25.0f : 120.0f;
    const Aabb query = BoxFromCenter(c, {r, r, r});

    bvh_ids.clear();
    brute_ids.clear();
    bvh.QueryAabb(query, [&](u64 id) { bvh_ids.push_back(id); });
    for (const auto &e : entities) {
      if (e.box.Intersects(query))
        brute_ids.push_back(e.id);
    }
    std::sort(bvh_ids.begin(), bvh_ids.end());
    std::sort(brute_ids.begin(), brute_ids.end());
    REQUIRE(bvh_ids == brute_ids);
  }

  /* Parity 2: 20 random Sphere queries vs brute-force ground truth. */
  for (int q = 0; q < 20; ++q) {
    const glm::vec3 c{pos_dist(rng), pos_dist(rng), pos_dist(rng)};
    const f32 radius = (q < 10) ? 30.0f : 140.0f;
    const f32 radius_sq = radius * radius;

    bvh_ids.clear();
    brute_ids.clear();
    bvh.QuerySphere(c, radius, [&](u64 id) { bvh_ids.push_back(id); });
    for (const auto &e : entities) {
      if (BrutePointToAabbDistSq(c, e.box) <= radius_sq)
        brute_ids.push_back(e.id);
    }
    std::sort(bvh_ids.begin(), bvh_ids.end());
    std::sort(brute_ids.begin(), brute_ids.end());
    REQUIRE(bvh_ids == brute_ids);
  }

  /* Parity 3: 10 perspective camera frustum queries vs brute-force ground truth. */
  for (int q = 0; q < 10; ++q) {
    const glm::vec3 eye{pos_dist(rng) * 0.5f, pos_dist(rng) * 0.5f, pos_dist(rng) * 0.5f};
    const glm::vec3 target{pos_dist(rng) * 0.3f, pos_dist(rng) * 0.3f, pos_dist(rng) * 0.3f};
    const glm::mat4 view = glm::lookAt(eye, target, glm::vec3{0.0f, 1.0f, 0.0f});
    const glm::mat4 proj = glm::perspective(glm::radians(60.0f), 16.0f / 9.0f, 0.5f, 450.0f);
    const std::array<glm::vec4, 6> planes = ExtractFrustumPlanes(proj * view);

    bvh_ids.clear();
    brute_ids.clear();
    bvh.QueryFrustum(planes, [&](u64 id) { bvh_ids.push_back(id); });
    for (const auto &e : entities) {
      if (BruteFrustumIntersectsAabb(e.box, planes))
        brute_ids.push_back(e.id);
    }
    std::sort(bvh_ids.begin(), bvh_ids.end());
    std::sort(brute_ids.begin(), brute_ids.end());
    REQUIRE(bvh_ids == brute_ids);
  }

  /* Parity 4: 30 random + axis-aligned raycasts (all hits AND max_dist-tightened closest hit). */
  std::uniform_real_distribution<f32> dir_dist(-1.0f, 1.0f);
  for (int q = 0; q < 30; ++q) {
    const glm::vec3 origin{pos_dist(rng), pos_dist(rng), pos_dist(rng)};
    glm::vec3 dir{dir_dist(rng), dir_dist(rng), dir_dist(rng)};
    if (q < 6) {
      dir = glm::vec3(0.0f);
      dir[q % 3] = (q < 3) ? 1.0f : -1.0f;
    } else if (glm::dot(dir, dir) < 1e-4f) {
      dir = {1.0f, 0.5f, -0.25f};
    }
    const f32 max_dist = (q % 2 == 0) ? 1200.0f : 350.0f;

    bvh_ids.clear();
    brute_ids.clear();
    bvh.QueryRay(origin, dir, max_dist, [&](u64 id, f32) { bvh_ids.push_back(id); });

    f32 brute_best_t = F32_MAX;
    bool brute_hit_any = false;
    for (const auto &e : entities) {
      f32 t = 0.0f;
      if (BruteRayIntersectsAabb(origin, dir, max_dist, e.box, t)) {
        brute_ids.push_back(e.id);
        if (!brute_hit_any || t < brute_best_t) {
          brute_best_t = t;
          brute_hit_any = true;
        }
      }
    }
    std::sort(bvh_ids.begin(), bvh_ids.end());
    std::sort(brute_ids.begin(), brute_ids.end());
    REQUIRE(bvh_ids == brute_ids);

    /* Closest-hit traversal with max_dist tightening must match brute_best_t. */
    f32 bvh_best_t = F32_MAX;
    bool bvh_hit_any = false;
    bvh.QueryRay(origin, dir, max_dist, [&](u64, f32 t) -> f32 {
      if (!bvh_hit_any || t < bvh_best_t) {
        bvh_best_t = t;
        bvh_hit_any = true;
      }
      return bvh_best_t;
    });
    REQUIRE(bvh_hit_any == brute_hit_any);
    if (brute_hit_any)
      CHECK(bvh_best_t == doctest::Approx(brute_best_t));
  }

  /* Parity 5: 20 random QueryNearest calls (unbounded and bounded max_dist). */
  for (int q = 0; q < 20; ++q) {
    const glm::vec3 pt{pos_dist(rng), pos_dist(rng), pos_dist(rng)};
    const f32 max_dist = (q < 10) ? F32_MAX : 40.0f;
    const f32 max_dist_sq = (q < 10) ? F32_MAX : (max_dist * max_dist);

    const auto bvh_nearest = bvh.QueryNearest(pt, max_dist);

    bool brute_found = false;
    u64 brute_id = 0u;
    f32 brute_dist_sq = max_dist_sq;
    for (const auto &e : entities) {
      const f32 d_sq = BrutePointToAabbDistSq(pt, e.box);
      if (d_sq < brute_dist_sq || (d_sq == brute_dist_sq && (!brute_found || e.id < brute_id))) {
        brute_dist_sq = d_sq;
        brute_id = e.id;
        brute_found = true;
      }
    }
    REQUIRE(bvh_nearest.has_value() == brute_found);
    if (brute_found) {
      CHECK(bvh_nearest->id == brute_id);
      CHECK(bvh_nearest->distance_sq == doctest::Approx(brute_dist_sq));
    }
  }

  /* Concurrent read-only queries across worker threads. */
  std::atomic<u32> found_self{0u};
  jobsystem::ParallelFor(0u, 500u, 25u, [&](u32 i) {
    const auto &e = entities[i];
    const auto nearest = bvh.QueryNearest(e.box.Center(), 1.0f);
    if (nearest.has_value() && nearest->distance_sq == 0.0f)
      found_self.fetch_add(1u, std::memory_order_relaxed);
  });
  CHECK(found_self.load() == 500u);
}

TEST_CASE("SpatialHash3D QueryAabb and QueryRay honor layer_mask filtering") {
  SpatialHash3D hash(SpatialHash3DConfig{.cell_size = 4.0f});
  const world::AABB box_a{.min = {-0.5f, -0.5f, -0.5f}, .max = {0.5f, 0.5f, 0.5f}};
  const world::AABB box_b{.min = {2.0f, -0.5f, -0.5f}, .max = {3.0f, 0.5f, 0.5f}};

  hash.Insert(101u, box_a, 1u);
  hash.Insert(202u, box_b, 2u);

  const world::AABB query_all{.min = {-1.0f, -1.0f, -1.0f}, .max = {4.0f, 1.0f, 1.0f}};
  SpatialQueryScratch scratch;

  std::vector<u64> hits_l1;
  hash.QueryAabb(query_all, Collect(hits_l1), scratch, 1u);
  REQUIRE(hits_l1.size() == 1u);
  CHECK(hits_l1[0] == 101u);

  std::vector<u64> hits_l2;
  hash.QueryAabb(query_all, Collect(hits_l2), 2u);
  REQUIRE(hits_l2.size() == 1u);
  CHECK(hits_l2[0] == 202u);

  std::vector<u64> hits_both;
  hash.QueryAabb(query_all, Collect(hits_both), 3u);
  CHECK(hits_both.size() == 2u);

  const auto ray_hits = [&](u32 mask) {
    std::vector<u64> ids;
    hash.QueryRay(
        {-2.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, 10.0f, [&](u64 id, f32) { ids.push_back(id); },
        scratch, mask);
    std::sort(ids.begin(), ids.end());
    return ids;
  };
  CHECK(ray_hits(1u) == std::vector<u64>{101u});
  CHECK(ray_hits(2u) == std::vector<u64>{202u});
  CHECK(ray_hits(3u) == std::vector<u64>{101u, 202u});
}

TEST_CASE("DynamicBvh and SpatialHash3D answer every shared query identically") {
  std::mt19937 rng(0x5EEDu);
  std::uniform_real_distribution<f32> pos(-60.0f, 60.0f);
  std::uniform_real_distribution<f32> half(0.1f, 3.0f);
  std::uniform_real_distribution<f32> unit(-1.0f, 1.0f);

  DynamicBvh bvh;
  /* Small cells and a low footprint cap so both grid and oversized entries exist. */
  SpatialHash3D hash(SpatialHash3DConfig{.cell_size = 4.0f, .max_cells_per_entry = 8u});
  for (u64 id = 1u; id <= 600u; ++id) {
    const f32 scale = (id % 50u == 0u) ? 8.0f : 1.0f;
    const Aabb box = BoxFromCenter({pos(rng), pos(rng), pos(rng)},
                                   glm::vec3{half(rng), half(rng), half(rng)} * scale);
    bvh.Insert(id, box);
    hash.Insert(id, box);
  }
  for (u64 id = 3u; id <= 600u; id += 7u) {
    CHECK(bvh.Remove(id));
    CHECK(hash.Remove(id));
  }
  REQUIRE(hash.OversizedCount() > 0u);
  REQUIRE(bvh.Count() == hash.Count());
  for (u64 id = 1u; id <= 600u; ++id) {
    const auto a = bvh.Bounds(id);
    const auto b = hash.Bounds(id);
    REQUIRE(a.has_value() == b.has_value());
    if (a) {
      CHECK(a->min == b->min);
      CHECK(a->max == b->max);
    }
  }

  const auto sorted = [](std::vector<u64> ids) {
    std::sort(ids.begin(), ids.end());
    return ids;
  };
  std::size_t reported = 0u;

  for (int q = 0; q < 60; ++q) {
    const glm::vec3 center{pos(rng), pos(rng), pos(rng)};
    const f32 extent = half(rng) * 8.0f;

    std::vector<u64> a;
    std::vector<u64> b;
    const Aabb box = BoxFromCenter(center, glm::vec3{extent});
    bvh.QueryAabb(box, Collect(a));
    hash.QueryAabb(box, Collect(b));
    REQUIRE(sorted(a) == sorted(b));
    reported += a.size();

    a.clear();
    b.clear();
    bvh.QuerySphere(center, extent, Collect(a));
    hash.QuerySphere(center, extent, Collect(b));
    REQUIRE(sorted(a) == sorted(b));

    a.clear();
    b.clear();
    const glm::mat4 view = glm::lookAt(center, center + glm::vec3{unit(rng), 0.2f, -1.0f},
                                       glm::vec3{0.0f, 1.0f, 0.0f});
    const auto planes =
        ExtractFrustumPlanes(glm::perspective(glm::radians(55.0f), 1.5f, 0.5f, 80.0f) * view);
    bvh.QueryFrustum(planes, Collect(a));
    hash.QueryFrustum(planes, Collect(b));
    REQUIRE(sorted(a) == sorted(b));
    reported += a.size();

    const glm::vec3 direction{unit(rng), unit(rng), unit(rng) + 0.01f};
    const auto bvh_hits = SortedRayHits(bvh, center, direction, 90.0f);
    const auto hash_hits = SortedRayHits(hash, center, direction, 90.0f);
    REQUIRE(bvh_hits.size() == hash_hits.size());
    for (std::size_t i = 0u; i < bvh_hits.size(); ++i) {
      CHECK(bvh_hits[i].id == hash_hits[i].id);
      CHECK(bvh_hits[i].distance == doctest::Approx(hash_hits[i].distance));
    }
    const auto bvh_closest = bvh.QueryRayClosest(center, direction, 90.0f);
    const auto hash_closest = hash.QueryRayClosest(center, direction, 90.0f);
    REQUIRE(bvh_closest.has_value() == !bvh_hits.empty());
    REQUIRE(hash_closest.has_value() == bvh_closest.has_value());
    if (bvh_closest) {
      CHECK(bvh_closest->id == bvh_hits.front().id);
      CHECK(hash_closest->id == bvh_closest->id);
    }

    const auto bvh_nearest = bvh.QueryNearest(center, 30.0f);
    const auto hash_nearest = hash.QueryNearest(center, 30.0f);
    REQUIRE(bvh_nearest.has_value() == hash_nearest.has_value());
    if (bvh_nearest)
      CHECK(bvh_nearest->id == hash_nearest->id);
  }
  CHECK(reported > 0u);

  /* A bool callback stops both structures after the first match. */
  const Aabb everything = BoxFromCenter(glm::vec3{0.0f}, glm::vec3{200.0f});
  u32 bvh_calls = 0u;
  u32 hash_calls = 0u;
  bvh.QueryAabb(everything, [&](u64) {
    ++bvh_calls;
    return false;
  });
  hash.QueryAabb(everything, [&](u64) {
    ++hash_calls;
    return false;
  });
  CHECK(bvh_calls == 1u);
  CHECK(hash_calls == 1u);
}

TEST_CASE("SpatialHash3D const queries after boundary removal are safe concurrently") {
  SpatialHash3D hash;
  hash.Insert(1u, BoxFromCenter(glm::vec3{-100.0f, 0.0f, 0.0f}, glm::vec3{1.0f}));
  hash.Insert(2u, BoxFromCenter(glm::vec3{0.0f, 0.0f, 0.0f}, glm::vec3{1.0f}));
  hash.Insert(3u, BoxFromCenter(glm::vec3{100.0f, 0.0f, 0.0f}, glm::vec3{1.0f}));
  REQUIRE(hash.Remove(1u));
  CHECK(hash.MinActiveCell().x == -1);

  const SpatialHash3D &ro = hash;
  std::atomic<u32> ok{0u};
  std::vector<std::thread> readers;
  for (int t = 0; t < 4; ++t) {
    readers.emplace_back([&] {
      bool good = true;
      for (int i = 0; i < 64; ++i) {
        std::vector<u64> hits;
        ro.QueryAabb(BoxFromCenter(glm::vec3{0.0f}, glm::vec3{200.0f}), Collect(hits));
        good &= (hits.size() == 2u) && (ro.MinActiveCell().x == -1) &&
                ro.QueryRayClosest(glm::vec3{-5.0f, 0.0f, 0.0f}, glm::vec3{1.0f, 0.0f, 0.0f}, 20.0f)
                    .has_value();
      }
      if (good)
        ok.fetch_add(1u, std::memory_order_relaxed);
    });
  }
  for (auto &th : readers)
    th.join();
  CHECK(ok.load() == 4u);
}

TEST_CASE("DynamicBvh maintains O(log N) AVL height and drops zero leaves on 600 nested boxes") {
  mosaic::spatial::DynamicBvh bvh;
  constexpr u32 kCount = 600u;
  for (u32 i = 0u; i < kCount; ++i) {
    const f32 hi = 1.0f + 0.01f * static_cast<f32>(i);
    bvh.Insert(i, AABB{.min = {0.0f, 0.0f, 0.0f}, .max = {hi, hi, hi}});
  }
  CHECK(bvh.Validate());
  /* AVL upper bound for 600 leaves is <= 15 (far below the old 300 degenerate height). */
  CHECK(bvh.Height() <= 20);

  /* QueryRay must visit all 600 leaves (previously dropped 89 leaves at sp == 256). */
  std::vector<u64> ray_hits;
  bvh.QueryRay({-1.0f, 0.5f, 0.5f}, {1.0f, 0.0f, 0.0f}, 100.0f,
               [&](u64 id, f32) { ray_hits.push_back(id); });
  CHECK(ray_hits.size() == kCount);

  const auto closest = bvh.QueryRayClosest({-1.0f, 0.5f, 0.5f}, {1.0f, 0.0f, 0.0f}, 100.0f);
  REQUIRE(closest.has_value());
  CHECK(closest->id == 0u);

  const auto nearest = bvh.QueryNearest({0.5f, 0.5f, 0.5f});
  REQUIRE(nearest.has_value());
  CHECK(nearest->id == 0u);
}

TEST_CASE("DynamicBvh and SpatialHash3D reject NaN frustum planes with 0 hits") {
  mosaic::spatial::DynamicBvh bvh;
  SpatialHash3D hash;
  const AABB box = BoxFromCenter({0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f});
  bvh.Insert(1u, box);
  hash.Insert(1u, box);

  const f32 nan = std::numeric_limits<f32>::quiet_NaN();
  const std::array<glm::vec4, 6> nan_planes = {
      glm::vec4{nan, 0.0f, 0.0f, 1.0f},   glm::vec4{-1.0f, 0.0f, 0.0f, 10.0f},
      glm::vec4{0.0f, 1.0f, 0.0f, 10.0f}, glm::vec4{0.0f, -1.0f, 0.0f, 10.0f},
      glm::vec4{0.0f, 0.0f, 1.0f, 10.0f}, glm::vec4{0.0f, 0.0f, -1.0f, 10.0f},
  };

  std::vector<u64> bvh_hits;
  std::vector<u64> hash_hits;
  bvh.QueryFrustum(nan_planes, Collect(bvh_hits));
  hash.QueryFrustum(nan_planes, Collect(hash_hits));
  CHECK(bvh_hits.empty());
  CHECK(hash_hits.empty());
}

TEST_CASE("SpatialHash3D handles tiny cell_size QueryKNearest, NaN/negative radius, huge "
          "QuerySphere, and out-of-range coordinates") {
  /* 1. Tiny cell_size + huge max_radius must not trigger double->i64 overflow UB. */
  {
    SpatialHash3D hash(SpatialHash3DConfig{.cell_size = 0.001f});
    hash.Insert(7u, BoxFromCenter({0.0f, 0.0f, 0.0f}, {0.0002f, 0.0002f, 0.0002f}));
    std::vector<mosaic::spatial::NearestHit> hits;
    hash.QueryKNearest({0.0f, 0.0f, 0.0f}, 1u, 1e16f, hits);
    REQUIRE(hits.size() == 1u);
    CHECK(hits[0].id == 7u);
  }

  /* 2. NaN and negative radii are rejected by Insert and Update. */
  {
    SpatialHash3D hash;
    const f32 nan = std::numeric_limits<f32>::quiet_NaN();
    hash.Insert(1u, {0.0f, 0.0f, 0.0f}, nan);
    hash.Insert(2u, {0.0f, 0.0f, 0.0f}, -5.0f);
    CHECK(hash.Count() == 0u);

    hash.Insert(3u, {1.0f, 2.0f, 3.0f}, 2.0f);
    CHECK(hash.Count() == 1u);
    CHECK_FALSE(hash.Update(3u, {1.0f, 2.0f, 3.0f}, nan));
    CHECK_FALSE(hash.Update(3u, {1.0f, 2.0f, 3.0f}, -1.0f));
    const auto b = hash.Bounds(3u);
    REQUIRE(b.has_value());
    CHECK(b->max.x == doctest::Approx(3.0f));
  }

  /* 3. Huge QuerySphere where center + radius overflows f32 still finds grid entries. */
  {
    SpatialHash3D hash;
    hash.Insert(42u, BoxFromCenter({0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}));
    std::vector<u64> hits;
    hash.QuerySphere({2e38f, 0.0f, 0.0f}, 2.5e38f, Collect(hits));
    REQUIRE(hits.size() == 1u);
    CHECK(hits[0] == 42u);
  }

  /* 4. Coordinates beyond i32 cell range route to oversized_slots_ and remain queryable. */
  {
    SpatialHash3D hash(SpatialHash3DConfig{.cell_size = 8.0f});
    const AABB far_box{.min = {2e10f, 2e10f, 2e10f},
                       .max = {2e10f + 1.0f, 2e10f + 1.0f, 2e10f + 1.0f}};
    hash.Insert(99u, far_box);
    CHECK(hash.OversizedCount() == 1u);
    const auto hit =
        hash.QueryRayClosest({2e10f - 5.0f, 2e10f + 0.5f, 2e10f + 0.5f}, {1.0f, 0.0f, 0.0f}, 20.0f);
    REQUIRE(hit.has_value());
    CHECK(hit->id == 99u);
  }
}

TEST_CASE("DynamicBvh MakeFatAabb clamps extreme finite bounds and keeps SAH finite") {
  mosaic::spatial::DynamicBvh bvh;
  const AABB extreme{.min = {2.5e38f, -1.0f, -1.0f}, .max = {3.0e38f, 1.0f, 1.0f}};
  bvh.Insert(1u, extreme);
  bvh.Insert(2u, BoxFromCenter({-2.0e38f, 0.0f, 0.0f}, {1.0e20f, 1.0e20f, 1.0e20f}));
  bvh.Update(1u, extreme, {1.0e38f, 0.0f, 0.0f});
  CHECK(bvh.Validate());

  const auto fat = bvh.FatBounds(1u);
  REQUIRE(fat.has_value());
  CHECK(std::isfinite(fat->min.x));
  CHECK(std::isfinite(fat->max.x));
  CHECK(std::isfinite(fat->min.y));
  CHECK(std::isfinite(fat->max.y));
  CHECK(std::isfinite(fat->min.z));
  CHECK(std::isfinite(fat->max.z));
}
