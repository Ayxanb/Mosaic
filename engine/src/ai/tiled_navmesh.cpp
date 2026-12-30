#include <mosaic/ai/tiled_navmesh.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <deque>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <unordered_set>

#include <DetourCommon.h>
#include <DetourNavMesh.h>
#include <DetourNavMeshBuilder.h>
#include <DetourNavMeshQuery.h>
#include <Recast.h>

#include <mosaic/base/hash.hpp>
#include <mosaic/core/jobsystem.hpp>
#include <mosaic/spatial/spatial_hash_3d.hpp>

#include "ai_log.hpp"

namespace mosaic::ai {

namespace {

constexpr i32 kMaxPathPolys = 512;
constexpr i32 kMaxQueryNodes = 4096;
constexpr f32 kSnapHalfExtents[3] = {2.0f, 4.0f, 2.0f};

struct RecastTileScratch {
  rcHeightfield *solid = nullptr;
  rcCompactHeightfield *chf = nullptr;
  rcContourSet *cset = nullptr;
  rcPolyMesh *pmesh = nullptr;
  rcPolyMeshDetail *dmesh = nullptr;
  ~RecastTileScratch() {
    rcFreeHeightField(solid);
    rcFreeCompactHeightfield(chf);
    rcFreeContourSet(cset);
    rcFreePolyMesh(pmesh);
    rcFreePolyMeshDetail(dmesh);
  }
};

struct TileCoordHash {
  std::size_t operator()(const NavTileCoord &c) const noexcept {
    const u64 h =
        (static_cast<u64>(static_cast<u32>(c.x)) << 32u) | static_cast<u64>(static_cast<u32>(c.y));
    return static_cast<std::size_t>(base::SplitMix64(h));
  }
};

u32 NextPow2(u32 v) noexcept {
  if (v <= 1u)
    return 1u;
  --v;
  v |= v >> 1u;
  v |= v >> 2u;
  v |= v >> 4u;
  v |= v >> 8u;
  v |= v >> 16u;
  return v + 1u;
}

u32 Log2Pow2(u32 v) noexcept {
  u32 bits = 0u;
  while (v > 1u) {
    v >>= 1u;
    ++bits;
  }
  return bits;
}

NavPolyFlags DefaultFlagsForArea(NavArea area) noexcept {
  switch (area) {
  case NavArea::Null:
    return NavPolyFlags::None;
  case NavArea::Water:
    return NavPolyFlags::Swim;
  case NavArea::Door:
    return NavPolyFlags::Door;
  case NavArea::Jump:
    return NavPolyFlags::Jump;
  case NavArea::Climb:
    return NavPolyFlags::Climb;
  case NavArea::Ladder:
    return NavPolyFlags::Ladder;
  default:
    return NavPolyFlags::Walk;
  }
}

world::AABB ObstacleBounds(const NavObstacle &obs) noexcept {
  if (obs.shape == NavObstacleShape::Box) {
    return world::AABB{.min = glm::min(obs.box.min, obs.box.max),
                       .max = glm::max(obs.box.min, obs.box.max)};
  }
  const f32 r = std::max(0.0f, obs.radius);
  const f32 h = std::max(0.0f, obs.height);
  return world::AABB{
      .min = {obs.center.x - r, obs.center.y, obs.center.z - r},
      .max = {obs.center.x + r, obs.center.y + h, obs.center.z + r},
  };
}

world::AABB Moved(const world::AABB &box, const glm::vec3 &offset) noexcept {
  return {.min = box.min + offset, .max = box.max + offset};
}

NavObstacle Moved(NavObstacle obstacle, const glm::vec3 &offset) noexcept {
  obstacle.box = Moved(obstacle.box, offset);
  obstacle.center += offset;
  return obstacle;
}

dtQueryFilter MakeDetourFilter(const NavQueryFilter &f) noexcept {
  dtQueryFilter df;
  df.setIncludeFlags(static_cast<unsigned short>(f.include_flags));
  df.setExcludeFlags(static_cast<unsigned short>(f.exclude_flags));
  for (std::size_t i = 0u; i < NavQueryFilter::kMaxAreas; ++i)
    df.setAreaCost(static_cast<int>(i), f.area_costs[i]);
  return df;
}

struct TileBuildInput {
  i32 tx = 0;
  i32 ty = 0;
  u64 generation = 0u;
  NavMeshBuildConfig build_cfg{};
  i32 tile_size = 32;
  world::AABB tile_bounds{};
  NavTileGeometry geometry;
  std::vector<NavObstacle> obstacles;
  std::vector<NavOffMeshLink> off_mesh_links;
};

struct CompletedTileBuild {
  i32 tx = 0;
  i32 ty = 0;
  u64 generation = 0u;
  u8 *data = nullptr;
  i32 data_size = 0;

  CompletedTileBuild() = default;
  ~CompletedTileBuild() {
    if (data)
      dtFree(data);
  }
  CompletedTileBuild(CompletedTileBuild &&o) noexcept
      : tx(o.tx), ty(o.ty), generation(o.generation), data(o.data), data_size(o.data_size) {
    o.data = nullptr;
    o.data_size = 0;
  }
  CompletedTileBuild &operator=(CompletedTileBuild &&o) noexcept {
    if (this != &o) {
      if (data)
        dtFree(data);
      tx = o.tx;
      ty = o.ty;
      generation = o.generation;
      data = o.data;
      data_size = o.data_size;
      o.data = nullptr;
      o.data_size = 0;
    }
    return *this;
  }
  CompletedTileBuild(const CompletedTileBuild &) = delete;
  CompletedTileBuild &operator=(const CompletedTileBuild &) = delete;
};

CompletedTileBuild BuildTileWorker(const TileBuildInput &in) {
  CompletedTileBuild out;
  out.tx = in.tx;
  out.ty = in.ty;
  out.generation = in.generation;

  if (in.geometry.vertices.empty() || in.geometry.indices.size() < 3u)
    return out;

  const i32 nverts = static_cast<i32>(in.geometry.vertices.size());
  const i32 ntris = static_cast<i32>(in.geometry.indices.size() / 3u);
  const f32 *verts = &in.geometry.vertices[0].x;
  const i32 *tris = reinterpret_cast<const i32 *>(in.geometry.indices.data());

  rcContext ctx(false);
  rcConfig rc = {};
  rc.cs = in.build_cfg.cell_size;
  rc.ch = in.build_cfg.cell_height;
  rc.walkableSlopeAngle = in.build_cfg.walkable_slope_deg;
  rc.walkableHeight = static_cast<i32>(std::ceil(in.build_cfg.walkable_height / rc.ch));
  rc.walkableClimb = static_cast<i32>(std::floor(in.build_cfg.walkable_climb / rc.ch));
  rc.walkableRadius = static_cast<i32>(std::ceil(in.build_cfg.walkable_radius / rc.cs));
  rc.maxEdgeLen = static_cast<i32>(in.build_cfg.max_edge_len / rc.cs);
  rc.maxSimplificationError = in.build_cfg.max_simplification_err;
  rc.minRegionArea = static_cast<i32>(rcSqr(in.build_cfg.min_region_size));
  rc.mergeRegionArea = static_cast<i32>(rcSqr(in.build_cfg.merge_region_size));
  rc.maxVertsPerPoly = DT_VERTS_PER_POLYGON;
  rc.tileSize = in.tile_size;
  rc.borderSize = rc.walkableRadius + 3;
  rc.width = rc.tileSize + rc.borderSize * 2;
  rc.height = rc.tileSize + rc.borderSize * 2;
  rc.detailSampleDist =
      in.build_cfg.detail_sample_dist < 0.9f ? 0.0f : rc.cs * in.build_cfg.detail_sample_dist;
  rc.detailSampleMaxError = rc.ch * in.build_cfg.detail_sample_max_error;

  const f32 border_world = static_cast<f32>(rc.borderSize) * rc.cs;
  rc.bmin[0] = in.tile_bounds.min.x - border_world;
  rc.bmin[1] = in.tile_bounds.min.y;
  rc.bmin[2] = in.tile_bounds.min.z - border_world;
  rc.bmax[0] = in.tile_bounds.max.x + border_world;
  rc.bmax[1] = in.tile_bounds.max.y;
  rc.bmax[2] = in.tile_bounds.max.z + border_world;

  RecastTileScratch s;
  s.solid = rcAllocHeightfield();
  if (!s.solid ||
      !rcCreateHeightfield(&ctx, *s.solid, rc.width, rc.height, rc.bmin, rc.bmax, rc.cs, rc.ch)) {
    return out;
  }

  std::vector<u8> tri_areas(static_cast<std::size_t>(ntris), 0u);
  rcMarkWalkableTriangles(&ctx, rc.walkableSlopeAngle, verts, nverts, tris, ntris,
                          tri_areas.data());
  if (!rcRasterizeTriangles(&ctx, verts, nverts, tris, tri_areas.data(), ntris, *s.solid,
                            rc.walkableClimb)) {
    return out;
  }

  rcFilterLowHangingWalkableObstacles(&ctx, rc.walkableClimb, *s.solid);
  rcFilterLedgeSpans(&ctx, rc.walkableHeight, rc.walkableClimb, *s.solid);
  rcFilterWalkableLowHeightSpans(&ctx, rc.walkableHeight, *s.solid);

  s.chf = rcAllocCompactHeightfield();
  if (!s.chf ||
      !rcBuildCompactHeightfield(&ctx, rc.walkableHeight, rc.walkableClimb, *s.solid, *s.chf)) {
    return out;
  }

  /* Apply unwalkable cutouts BEFORE erosion so agent radius clears obstacles
   * cleanly. */
  for (const NavObstacle &obs : in.obstacles) {
    if (obs.area != NavArea::Null)
      continue;
    if (obs.shape == NavObstacleShape::Box) {
      const world::AABB b = ObstacleBounds(obs);
      const f32 bmin[3] = {b.min.x, b.min.y, b.min.z};
      const f32 bmax[3] = {b.max.x, b.max.y, b.max.z};
      rcMarkBoxArea(&ctx, bmin, bmax, RC_NULL_AREA, *s.chf);
    } else {
      const f32 pos[3] = {obs.center.x, obs.center.y, obs.center.z};
      rcMarkCylinderArea(&ctx, pos, obs.radius, obs.height, RC_NULL_AREA, *s.chf);
    }
  }

  if (!rcErodeWalkableArea(&ctx, rc.walkableRadius, *s.chf))
    return out;

  /* Apply walkable cost-modifier volumes AFTER erosion so area tags reach the
   * boundary. */
  for (const NavObstacle &obs : in.obstacles) {
    if (obs.area == NavArea::Null)
      continue;
    const u8 area_id = static_cast<u8>(obs.area);
    if (obs.shape == NavObstacleShape::Box) {
      const world::AABB b = ObstacleBounds(obs);
      const f32 bmin[3] = {b.min.x, b.min.y, b.min.z};
      const f32 bmax[3] = {b.max.x, b.max.y, b.max.z};
      rcMarkBoxArea(&ctx, bmin, bmax, area_id, *s.chf);
    } else {
      const f32 pos[3] = {obs.center.x, obs.center.y, obs.center.z};
      rcMarkCylinderArea(&ctx, pos, obs.radius, obs.height, area_id, *s.chf);
    }
  }

  if (!rcBuildDistanceField(&ctx, *s.chf) ||
      !rcBuildRegions(&ctx, *s.chf, rc.borderSize, rc.minRegionArea, rc.mergeRegionArea)) {
    return out;
  }

  s.cset = rcAllocContourSet();
  if (!s.cset ||
      !rcBuildContours(&ctx, *s.chf, rc.maxSimplificationError, rc.maxEdgeLen, *s.cset)) {
    return out;
  }

  s.pmesh = rcAllocPolyMesh();
  if (!s.pmesh || !rcBuildPolyMesh(&ctx, *s.cset, rc.maxVertsPerPoly, *s.pmesh))
    return out;
  if (s.pmesh->npolys == 0)
    return out;

  s.dmesh = rcAllocPolyMeshDetail();
  if (!s.dmesh || !rcBuildPolyMeshDetail(&ctx, *s.pmesh, *s.chf, rc.detailSampleDist,
                                         rc.detailSampleMaxError, *s.dmesh)) {
    return out;
  }

  for (i32 i = 0; i < s.pmesh->npolys; ++i) {
    if (s.pmesh->areas[i] == RC_WALKABLE_AREA) {
      s.pmesh->areas[i] = static_cast<u8>(NavArea::Ground);
      s.pmesh->flags[i] = static_cast<u16>(NavPolyFlags::Walk);
    } else {
      const auto area = static_cast<NavArea>(s.pmesh->areas[i]);
      s.pmesh->flags[i] = static_cast<u16>(DefaultFlagsForArea(area));
    }
  }

  std::vector<f32> off_verts;
  std::vector<f32> off_rad;
  std::vector<u16> off_flags;
  std::vector<u8> off_areas;
  std::vector<u8> off_dirs;
  std::vector<u32> off_ids;
  if (!in.off_mesh_links.empty()) {
    const std::size_t n = in.off_mesh_links.size();
    off_verts.reserve(n * 6u);
    off_rad.reserve(n);
    off_flags.reserve(n);
    off_areas.reserve(n);
    off_dirs.reserve(n);
    off_ids.reserve(n);
    for (const NavOffMeshLink &link : in.off_mesh_links) {
      off_verts.push_back(link.start.x);
      off_verts.push_back(link.start.y);
      off_verts.push_back(link.start.z);
      off_verts.push_back(link.end.x);
      off_verts.push_back(link.end.y);
      off_verts.push_back(link.end.z);
      off_rad.push_back(std::max(0.1f, link.radius));
      const NavPolyFlags f = link.enabled ? link.flags : NavPolyFlags::Disabled;
      off_flags.push_back(static_cast<u16>(f));
      off_areas.push_back(static_cast<u8>(link.area));
      off_dirs.push_back(link.bidirectional ? static_cast<u8>(DT_OFFMESH_CON_BIDIR) : 0u);
      off_ids.push_back(link.user_id);
    }
  }

  dtNavMeshCreateParams params = {};
  params.verts = s.pmesh->verts;
  params.vertCount = s.pmesh->nverts;
  params.polys = s.pmesh->polys;
  params.polyAreas = s.pmesh->areas;
  params.polyFlags = s.pmesh->flags;
  params.polyCount = s.pmesh->npolys;
  params.nvp = s.pmesh->nvp;
  params.detailMeshes = s.dmesh->meshes;
  params.detailVerts = s.dmesh->verts;
  params.detailVertsCount = s.dmesh->nverts;
  params.detailTris = s.dmesh->tris;
  params.detailTriCount = s.dmesh->ntris;
  params.offMeshConVerts = off_verts.empty() ? nullptr : off_verts.data();
  params.offMeshConRad = off_rad.empty() ? nullptr : off_rad.data();
  params.offMeshConFlags = off_flags.empty() ? nullptr : off_flags.data();
  params.offMeshConAreas = off_areas.empty() ? nullptr : off_areas.data();
  params.offMeshConDir = off_dirs.empty() ? nullptr : off_dirs.data();
  params.offMeshConUserID = off_ids.empty() ? nullptr : off_ids.data();
  params.offMeshConCount = static_cast<i32>(in.off_mesh_links.size());
  params.walkableHeight = in.build_cfg.walkable_height;
  params.walkableRadius = in.build_cfg.walkable_radius;
  params.walkableClimb = in.build_cfg.walkable_climb;
  params.tileX = in.tx;
  params.tileY = in.ty;
  params.tileLayer = 0;
  rcVcopy(params.bmin, s.pmesh->bmin);
  rcVcopy(params.bmax, s.pmesh->bmax);
  params.cs = rc.cs;
  params.ch = rc.ch;
  params.buildBvTree = true;

  u8 *nav_data = nullptr;
  i32 nav_data_size = 0;
  if (dtCreateNavMeshData(&params, &nav_data, &nav_data_size)) {
    out.data = nav_data;
    out.data_size = nav_data_size;
  }
  return out;
}

[[nodiscard]] bool IsFiniteVec3(const glm::vec3 &v) noexcept {
  return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

} /* anonymous namespace */

struct TiledNavMesh::Impl {
  TiledNavMeshConfig cfg;
  /* Everything in here stays in the coordinates of cfg.origin; this leads there from those of the
     callers. */
  glm::vec3 offset{0.0f};
  f32 tile_world_size = 0.0f;
  f32 border_world = 0.0f;
  i32 tile_count_x = 0;
  i32 tile_count_y = 0;

  /* Monotonic per-instance id preventing ABA reuse across TiledNavMesh
     destructions/reconstructions in per-thread dtNavMeshQuery caches. */
  u64 instance_id = NextInstanceId();
  dtNavMesh *mesh = nullptr;

  /* Shared lock for concurrent queries; unique lock for tile commit swaps. */
  mutable std::shared_mutex mesh_mutex;

  static u64 NextInstanceId() noexcept {
    static std::atomic<u64> counter{1u};
    return counter.fetch_add(1u, std::memory_order_relaxed);
  }

  /* Geometry source & optional static triangle spatial index. */
  mutable std::mutex state_mutex;
  NavGeometryProvider geometry_provider;
  std::vector<glm::vec3> static_verts;
  std::vector<u32> static_indices;
  spatial::SpatialHash3D static_tri_index;
  bool has_static_geometry = false;

  /* Dynamic off-mesh links and obstacles. */
  NavOffMeshLinkId next_link_id = 1u;
  NavObstacleId next_obstacle_id = 1u;
  std::unordered_map<NavOffMeshLinkId, NavOffMeshLink> off_mesh_links;
  std::unordered_map<NavObstacleId, NavObstacle> obstacles;

  /* Dirty-tile queue and per-tile monotonic generations. */
  struct TileRecord {
    u64 requested_gen = 0u;
    u64 built_gen = 0u;
    bool in_queue = false;
    bool has_tile = false;
  };
  std::unordered_map<NavTileCoord, TileRecord, TileCoordHash> tile_records;
  std::deque<NavTileCoord> dirty_queue;

  /* Async tile build jobs and completed tile handoff queue. */
  jobsystem::Counter build_counter;
  std::atomic<u32> in_flight_jobs{0u};
  std::mutex completed_mutex;
  std::deque<CompletedTileBuild> completed_tiles;

  std::atomic<u64> nav_version{0u};
  u32 active_tile_count = 0u;
  std::unique_ptr<std::atomic<u64>[]> tile_versions;
  std::size_t tile_version_count = 0u;

  [[nodiscard]] u64 LoadTileVersion(i32 tx, i32 ty) const noexcept {
    if (!tile_versions || !TileInBounds(tx, ty))
      return 0u;
    const std::size_t idx = static_cast<std::size_t>(ty) * static_cast<std::size_t>(tile_count_x) +
                            static_cast<std::size_t>(tx);
    return idx < tile_version_count ? tile_versions[idx].load(std::memory_order_acquire) : 0u;
  }

  void StoreTileVersion(i32 tx, i32 ty, u64 ver) noexcept {
    if (!tile_versions || !TileInBounds(tx, ty))
      return;
    const std::size_t idx = static_cast<std::size_t>(ty) * static_cast<std::size_t>(tile_count_x) +
                            static_cast<std::size_t>(tx);
    if (idx < tile_version_count)
      tile_versions[idx].store(ver, std::memory_order_release);
  }

  ~Impl() {
    build_counter.Wait();
    {
      std::lock_guard lock(completed_mutex);
      completed_tiles.clear();
    }
    if (mesh) {
      dtFreeNavMesh(mesh);
      mesh = nullptr;
    }
  }

  /* Per-thread cache of Detour query instances keyed by (instance_id,
     nav_version, mesh). Eliminates mutex contention on parallel pathfinding
     queries while cleanly re-initializing on tile commits/rebuilds and freeing
     on thread exit. */
  struct ThreadQueryCache {
    struct Slot {
      u64 instance_id = 0u;
      u64 nav_version = 0u;
      const dtNavMesh *mesh = nullptr;
      dtNavMeshQuery *query = nullptr;
      bool in_use = false;
    };
    static constexpr std::size_t kMaxSlots = 4u;
    Slot slots[kMaxSlots]{};

    ~ThreadQueryCache() {
      for (Slot &s : slots) {
        if (s.query) {
          dtFreeNavMeshQuery(s.query);
          s.query = nullptr;
        }
      }
    }
  };

  struct ScopedQuery {
    dtNavMeshQuery *query = nullptr;
    ThreadQueryCache::Slot *slot = nullptr;
    bool owns_temp = false;

    explicit ScopedQuery(const Impl *o) {
      if (!o || !o->mesh)
        return;

      thread_local ThreadQueryCache cache;
      const u64 id = o->instance_id;
      const u64 ver = o->nav_version.load(std::memory_order_acquire);

      ThreadQueryCache::Slot *chosen = nullptr;
      ThreadQueryCache::Slot *empty_slot = nullptr;
      ThreadQueryCache::Slot *evict_slot = nullptr;

      for (ThreadQueryCache::Slot &s : cache.slots) {
        if (s.in_use)
          continue;
        if (s.instance_id == id) {
          chosen = &s;
          break;
        }
        if (!s.query && !empty_slot)
          empty_slot = &s;
        if (!evict_slot)
          evict_slot = &s;
      }

      if (!chosen)
        chosen = empty_slot ? empty_slot : evict_slot;

      if (chosen) {
        if (!chosen->query) {
          chosen->query = dtAllocNavMeshQuery();
          chosen->instance_id = 0u;
          chosen->mesh = nullptr;
        }
        if (chosen->query) {
          const bool needs_init =
              (chosen->instance_id != id || chosen->mesh != o->mesh || chosen->nav_version != ver);
          if (!needs_init || dtStatusSucceed(chosen->query->init(o->mesh, kMaxQueryNodes))) {
            chosen->instance_id = id;
            chosen->mesh = o->mesh;
            chosen->nav_version = ver;
            chosen->in_use = true;
            slot = chosen;
            query = chosen->query;
          } else {
            chosen->instance_id = 0u;
            chosen->mesh = nullptr;
          }
        }
        return;
      }

      /* Fallback if >kMaxSlots nested queries are active simultaneously on the
         same thread: allocate a temporary query with zero mutex contention. */
      dtNavMeshQuery *q = dtAllocNavMeshQuery();
      if (q && dtStatusSucceed(q->init(o->mesh, kMaxQueryNodes))) {
        query = q;
        owns_temp = true;
      } else {
        dtFreeNavMeshQuery(q);
      }
    }

    ~ScopedQuery() {
      if (slot) {
        slot->in_use = false;
      } else if (owns_temp && query) {
        dtFreeNavMeshQuery(query);
      }
    }

    ScopedQuery(const ScopedQuery &) = delete;
    ScopedQuery &operator=(const ScopedQuery &) = delete;
  };

  [[nodiscard]] bool TileInBounds(i32 tx, i32 ty) const noexcept {
    return tx >= 0 && ty >= 0 && tx < tile_count_x && ty < tile_count_y;
  }

  [[nodiscard]] NavTileCoord WorldToTile(glm::vec3 p) const noexcept {
    return NavTileCoord{
        static_cast<i32>(std::floor((p.x - cfg.world_bounds.min.x) / tile_world_size)),
        static_cast<i32>(std::floor((p.z - cfg.world_bounds.min.z) / tile_world_size)),
    };
  }

  [[nodiscard]] world::AABB TileBounds(i32 tx, i32 ty) const noexcept {
    const f32 x0 = cfg.world_bounds.min.x + static_cast<f32>(tx) * tile_world_size;
    const f32 z0 = cfg.world_bounds.min.z + static_cast<f32>(ty) * tile_world_size;
    return world::AABB{
        .min = {x0, cfg.world_bounds.min.y, z0},
        .max = {x0 + tile_world_size, cfg.world_bounds.max.y, z0 + tile_world_size},
    };
  }

  void MarkTileDirtyLocked(i32 tx, i32 ty) {
    if (!TileInBounds(tx, ty))
      return;
    TileRecord &rec = tile_records[NavTileCoord{tx, ty}];
    ++rec.requested_gen;
    if (!rec.in_queue) {
      rec.in_queue = true;
      dirty_queue.push_back(NavTileCoord{tx, ty});
    }
  }

  void MarkBoundsDirtyLocked(const world::AABB &raw_bounds) {
    const glm::vec3 bmin = glm::min(raw_bounds.min, raw_bounds.max) - glm::vec3(border_world);
    const glm::vec3 bmax = glm::max(raw_bounds.min, raw_bounds.max) + glm::vec3(border_world);
    const NavTileCoord t0 = WorldToTile(bmin);
    const NavTileCoord t1 = WorldToTile(bmax);
    const i32 x0 = std::max(0, t0.x);
    const i32 y0 = std::max(0, t0.y);
    const i32 x1 = std::min(tile_count_x - 1, t1.x);
    const i32 y1 = std::min(tile_count_y - 1, t1.y);
    for (i32 ty = y0; ty <= y1; ++ty)
      for (i32 tx = x0; tx <= x1; ++tx)
        MarkTileDirtyLocked(tx, ty);
  }

  void ExtractStaticGeometryLocked(const world::AABB &padded_bounds,
                                   NavTileGeometry &out_geom) const {
    out_geom.vertices.clear();
    out_geom.indices.clear();
    if (!has_static_geometry || static_indices.size() < 3u)
      return;

    std::vector<u64> tri_ids;
    static_tri_index.QueryAabb(padded_bounds, [&](u64 id) { tri_ids.push_back(id); });
    /* Query order is unspecified; tile geometry must not depend on it. */
    std::sort(tri_ids.begin(), tri_ids.end());
    if (tri_ids.empty())
      return;

    std::unordered_map<u32, u32> remap;
    remap.reserve(tri_ids.size() * 2u);
    out_geom.indices.reserve(tri_ids.size() * 3u);

    for (const u64 tid : tri_ids) {
      const std::size_t base = static_cast<std::size_t>(tid) * 3u;
      if (base + 2u >= static_indices.size())
        continue;
      for (std::size_t k = 0u; k < 3u; ++k) {
        const u32 old_idx = static_indices[base + k];
        auto [it, inserted] = remap.emplace(old_idx, static_cast<u32>(out_geom.vertices.size()));
        if (inserted)
          out_geom.vertices.push_back(static_verts[old_idx]);
        out_geom.indices.push_back(it->second);
      }
    }
  }
};

TiledNavMesh::TiledNavMesh(std::unique_ptr<Impl> impl) noexcept : impl_(std::move(impl)) {}
TiledNavMesh::TiledNavMesh() noexcept = default;
TiledNavMesh::~TiledNavMesh() = default;
TiledNavMesh::TiledNavMesh(TiledNavMesh &&) noexcept = default;
TiledNavMesh &TiledNavMesh::operator=(TiledNavMesh &&) noexcept = default;

Result<TiledNavMesh> TiledNavMesh::Create(const TiledNavMeshConfig &cfg) {
  if (cfg.build.cell_size <= 1e-4f || cfg.build.cell_height <= 1e-4f || cfg.tile_size < 8) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                 "TiledNavMesh: invalid cell_size, cell_height, or tile_size"});
  }
  if (cfg.world_bounds.max.x <= cfg.world_bounds.min.x ||
      cfg.world_bounds.max.y <= cfg.world_bounds.min.y ||
      cfg.world_bounds.max.z <= cfg.world_bounds.min.z) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "TiledNavMesh: invalid world_bounds"});
  }

  const u32 tile_bits = Log2Pow2(NextPow2(std::max(1u, cfg.max_tiles)));
  const u32 poly_bits = Log2Pow2(NextPow2(std::max(1u, cfg.max_polys_per_tile)));
  if (tile_bits + poly_bits > 22u) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                 "TiledNavMesh: max_tiles * max_polys_per_tile "
                                 "exceeds 32-bit Detour polyref limit"});
  }

  auto impl = std::make_unique<Impl>();
  impl->cfg = cfg;
  impl->tile_world_size = static_cast<f32>(cfg.tile_size) * cfg.build.cell_size;
  const i32 border_vox =
      static_cast<i32>(std::ceil(cfg.build.walkable_radius / cfg.build.cell_size)) + 3;
  impl->border_world = static_cast<f32>(border_vox) * cfg.build.cell_size;

  const f32 span_x = cfg.world_bounds.max.x - cfg.world_bounds.min.x;
  const f32 span_z = cfg.world_bounds.max.z - cfg.world_bounds.min.z;
  impl->tile_count_x = std::max(1, static_cast<i32>(std::ceil(span_x / impl->tile_world_size)));
  impl->tile_count_y = std::max(1, static_cast<i32>(std::ceil(span_z / impl->tile_world_size)));
  impl->tile_version_count =
      static_cast<std::size_t>(impl->tile_count_x) * static_cast<std::size_t>(impl->tile_count_y);
  impl->tile_versions = std::make_unique<std::atomic<u64>[]>(impl->tile_version_count);
  for (std::size_t i = 0u; i < impl->tile_version_count; ++i)
    impl->tile_versions[i].store(0u, std::memory_order_relaxed);

  dtNavMeshParams params = {};
  params.orig[0] = cfg.world_bounds.min.x;
  params.orig[1] = cfg.world_bounds.min.y;
  params.orig[2] = cfg.world_bounds.min.z;
  params.tileWidth = impl->tile_world_size;
  params.tileHeight = impl->tile_world_size;
  params.maxTiles = static_cast<i32>(cfg.max_tiles);
  params.maxPolys = static_cast<i32>(cfg.max_polys_per_tile);

  impl->mesh = dtAllocNavMesh();
  if (!impl->mesh || dtStatusFailed(impl->mesh->init(&params))) {
    dtFreeNavMesh(impl->mesh);
    impl->mesh = nullptr;
    return std::unexpected(
        Error{ErrorCategory::DeviceFailure, "TiledNavMesh: dtNavMesh::init failed"});
  }

  return TiledNavMesh(std::move(impl));
}

void TiledNavMesh::SetOrigin(const glm::dvec3 &origin) noexcept {
  if (impl_)
    impl_->offset = glm::vec3(origin - impl_->cfg.origin);
}

void TiledNavMesh::SetGeometryProvider(NavGeometryProvider provider) {
  if (!impl_)
    return;
  std::lock_guard lock(impl_->state_mutex);
  impl_->geometry_provider = std::move(provider);
  impl_->has_static_geometry = false;
  impl_->static_verts.clear();
  impl_->static_indices.clear();
  impl_->static_tri_index.Clear();
}

void TiledNavMesh::SetStaticGeometry(std::vector<glm::vec3> vertices, std::vector<u32> indices) {
  if (!impl_)
    return;
  std::lock_guard lock(impl_->state_mutex);
  impl_->geometry_provider = nullptr;
  impl_->static_verts = std::move(vertices);
  for (glm::vec3 &vertex : impl_->static_verts)
    vertex += impl_->offset;
  impl_->static_indices = std::move(indices);
  impl_->static_tri_index =
      spatial::SpatialHash3D(spatial::SpatialHash3DConfig{.cell_size = impl_->tile_world_size});

  const std::size_t ntris = impl_->static_indices.size() / 3u;
  impl_->static_tri_index.ReserveEntries(ntris);
  for (std::size_t t = 0u; t < ntris; ++t) {
    const u32 i0 = impl_->static_indices[t * 3u + 0u];
    const u32 i1 = impl_->static_indices[t * 3u + 1u];
    const u32 i2 = impl_->static_indices[t * 3u + 2u];
    if (i0 >= impl_->static_verts.size() || i1 >= impl_->static_verts.size() ||
        i2 >= impl_->static_verts.size()) {
      continue;
    }
    world::AABB tri_box;
    tri_box.Expand(impl_->static_verts[i0]);
    tri_box.Expand(impl_->static_verts[i1]);
    tri_box.Expand(impl_->static_verts[i2]);
    impl_->static_tri_index.Insert(static_cast<u64>(t), tri_box);
  }
  impl_->has_static_geometry = true;
}

void TiledNavMesh::MarkTileDirty(i32 tx, i32 ty) {
  if (!impl_)
    return;
  std::lock_guard lock(impl_->state_mutex);
  impl_->MarkTileDirtyLocked(tx, ty);
}

void TiledNavMesh::MarkBoundsDirty(const world::AABB &bounds) {
  if (!impl_)
    return;
  std::lock_guard lock(impl_->state_mutex);
  impl_->MarkBoundsDirtyLocked(Moved(bounds, impl_->offset));
}

void TiledNavMesh::MarkAllTilesDirty() {
  if (!impl_)
    return;
  std::lock_guard lock(impl_->state_mutex);
  for (i32 ty = 0; ty < impl_->tile_count_y; ++ty)
    for (i32 tx = 0; tx < impl_->tile_count_x; ++tx)
      impl_->MarkTileDirtyLocked(tx, ty);
}

NavOffMeshLinkId TiledNavMesh::AddOffMeshLink(const NavOffMeshLink &desc) {
  if (!impl_)
    return kInvalidNavOffMeshLinkId;
  NavOffMeshLink link = desc;
  link.start += impl_->offset;
  link.end += impl_->offset;
  std::lock_guard lock(impl_->state_mutex);
  const NavOffMeshLinkId id = impl_->next_link_id++;
  impl_->off_mesh_links.emplace(id, link);

  const NavTileCoord t0 = impl_->WorldToTile(link.start);
  const NavTileCoord t1 = impl_->WorldToTile(link.end);
  impl_->MarkTileDirtyLocked(t0.x, t0.y);
  if (t1 != t0)
    impl_->MarkTileDirtyLocked(t1.x, t1.y);
  return id;
}

bool TiledNavMesh::RemoveOffMeshLink(NavOffMeshLinkId id) {
  if (!impl_)
    return false;
  std::lock_guard lock(impl_->state_mutex);
  const auto it = impl_->off_mesh_links.find(id);
  if (it == impl_->off_mesh_links.end())
    return false;

  const NavTileCoord t0 = impl_->WorldToTile(it->second.start);
  const NavTileCoord t1 = impl_->WorldToTile(it->second.end);
  impl_->off_mesh_links.erase(it);
  impl_->MarkTileDirtyLocked(t0.x, t0.y);
  if (t1 != t0)
    impl_->MarkTileDirtyLocked(t1.x, t1.y);
  return true;
}

bool TiledNavMesh::SetOffMeshLinkEnabled(NavOffMeshLinkId id, bool enabled) {
  if (!impl_)
    return false;
  std::lock_guard lock(impl_->state_mutex);
  const auto it = impl_->off_mesh_links.find(id);
  if (it == impl_->off_mesh_links.end())
    return false;
  if (it->second.enabled == enabled)
    return true;
  it->second.enabled = enabled;

  const NavTileCoord t0 = impl_->WorldToTile(it->second.start);
  const NavTileCoord t1 = impl_->WorldToTile(it->second.end);
  impl_->MarkTileDirtyLocked(t0.x, t0.y);
  if (t1 != t0)
    impl_->MarkTileDirtyLocked(t1.x, t1.y);
  return true;
}

NavObstacleId TiledNavMesh::AddObstacle(const NavObstacle &desc) {
  if (!impl_)
    return kInvalidNavObstacleId;
  const NavObstacle obstacle = Moved(desc, impl_->offset);
  std::lock_guard lock(impl_->state_mutex);
  const NavObstacleId id = impl_->next_obstacle_id++;
  impl_->obstacles.emplace(id, obstacle);
  impl_->MarkBoundsDirtyLocked(ObstacleBounds(obstacle));
  return id;
}

bool TiledNavMesh::UpdateObstacle(NavObstacleId id, const NavObstacle &desc) {
  if (!impl_)
    return false;
  const NavObstacle obstacle = Moved(desc, impl_->offset);
  std::lock_guard lock(impl_->state_mutex);
  const auto it = impl_->obstacles.find(id);
  if (it == impl_->obstacles.end())
    return false;
  const world::AABB old_bounds = ObstacleBounds(it->second);
  it->second = obstacle;
  impl_->MarkBoundsDirtyLocked(old_bounds);
  impl_->MarkBoundsDirtyLocked(ObstacleBounds(obstacle));
  return true;
}

bool TiledNavMesh::RemoveObstacle(NavObstacleId id) {
  if (!impl_)
    return false;
  std::lock_guard lock(impl_->state_mutex);
  const auto it = impl_->obstacles.find(id);
  if (it == impl_->obstacles.end())
    return false;
  const world::AABB old_bounds = ObstacleBounds(it->second);
  impl_->obstacles.erase(it);
  impl_->MarkBoundsDirtyLocked(old_bounds);
  return true;
}

u32 TiledNavMesh::DispatchDirtyTiles(u32 max_jobs) {
  if (!impl_)
    return 0u;
  const u32 budget = max_jobs > 0u ? max_jobs : std::max(1u, impl_->cfg.max_concurrent_tile_jobs);

  struct PendingTileInput {
    world::AABB padded_bounds{};
    std::shared_ptr<TileBuildInput> input;
  };
  std::vector<PendingTileInput> pending_inputs;
  NavGeometryProvider provider;
  {
    std::lock_guard lock(impl_->state_mutex);
    const u32 already_in_flight = impl_->in_flight_jobs.load(std::memory_order_acquire);
    const u32 can_dispatch = budget > already_in_flight ? (budget - already_in_flight) : 0u;
    if (can_dispatch == 0u || impl_->dirty_queue.empty())
      return 0u;

    provider = impl_->geometry_provider;
    pending_inputs.reserve(std::min<std::size_t>(can_dispatch, impl_->dirty_queue.size()));
    while (pending_inputs.size() < can_dispatch && !impl_->dirty_queue.empty()) {
      const NavTileCoord coord = impl_->dirty_queue.front();
      impl_->dirty_queue.pop_front();
      auto &rec = impl_->tile_records[coord];
      rec.in_queue = false;

      auto in = std::make_shared<TileBuildInput>();
      in->tx = coord.x;
      in->ty = coord.y;
      in->generation = rec.requested_gen;
      in->build_cfg = impl_->cfg.build;
      in->tile_size = impl_->cfg.tile_size;
      in->tile_bounds = impl_->TileBounds(coord.x, coord.y);

      const world::AABB padded_bounds{
          .min = {in->tile_bounds.min.x - impl_->border_world, in->tile_bounds.min.y,
                  in->tile_bounds.min.z - impl_->border_world},
          .max = {in->tile_bounds.max.x + impl_->border_world, in->tile_bounds.max.y,
                  in->tile_bounds.max.z + impl_->border_world},
      };

      if (!provider && impl_->has_static_geometry) {
        impl_->ExtractStaticGeometryLocked(padded_bounds, in->geometry);
      }

      for (const auto &[obs_id, obs] : impl_->obstacles) {
        (void)obs_id;
        if (ObstacleBounds(obs).Intersects(padded_bounds))
          in->obstacles.push_back(obs);
      }

      for (const auto &[link_id, link] : impl_->off_mesh_links) {
        (void)link_id;
        if (impl_->WorldToTile(link.start) == coord)
          in->off_mesh_links.push_back(link);
      }

      pending_inputs.push_back(PendingTileInput{padded_bounds, std::move(in)});
    }
  }

  /* Invoke user geometry_provider outside state_mutex so re-entrant calls into
     TiledNavMesh cannot self-deadlock. */
  std::vector<std::shared_ptr<TileBuildInput>> inputs;
  inputs.reserve(pending_inputs.size());
  for (auto &item : pending_inputs) {
    if (provider) {
      provider(Moved(item.padded_bounds, -impl_->offset), item.input->geometry);
      for (glm::vec3 &vertex : item.input->geometry.vertices)
        vertex += impl_->offset;
    }
    inputs.push_back(std::move(item.input));
  }

  Impl *raw_impl = impl_.get();
  for (auto &input : inputs) {
    raw_impl->in_flight_jobs.fetch_add(1u, std::memory_order_relaxed);
    raw_impl->build_counter.Submit(
        [raw_impl, in = std::move(input)](const jobsystem::JobArgs &) {
          CompletedTileBuild built = BuildTileWorker(*in);
          {
            std::lock_guard lock(raw_impl->completed_mutex);
            raw_impl->completed_tiles.push_back(std::move(built));
          }
          raw_impl->in_flight_jobs.fetch_sub(1u, std::memory_order_release);
        },
        jobsystem::Priority::Background);
  }
  return static_cast<u32>(inputs.size());
}

u32 TiledNavMesh::CommitCompletedTiles(u32 max_commits) {
  if (!impl_ || max_commits == 0u)
    return 0u;

  std::deque<CompletedTileBuild> batch;
  {
    std::lock_guard lock(impl_->completed_mutex);
    while (!impl_->completed_tiles.empty() && batch.size() < max_commits) {
      batch.push_back(std::move(impl_->completed_tiles.front()));
      impl_->completed_tiles.pop_front();
    }
  }
  if (batch.empty())
    return 0u;

  u32 committed = 0u;
  std::vector<NavTileCoord> committed_coords;
  committed_coords.reserve(batch.size());
  {
    std::unique_lock mesh_lock(impl_->mesh_mutex);
    std::lock_guard state_lock(impl_->state_mutex);

    for (CompletedTileBuild &built : batch) {
      const NavTileCoord coord{built.tx, built.ty};
      auto &rec = impl_->tile_records[coord];
      if (built.generation != rec.requested_gen || built.generation <= rec.built_gen)
        continue;

      const dtTileRef existing = impl_->mesh->getTileRefAt(built.tx, built.ty, 0);
      if (existing != 0u) {
        impl_->mesh->removeTile(existing, nullptr, nullptr);
        if (rec.has_tile && impl_->active_tile_count > 0u)
          --impl_->active_tile_count;
        rec.has_tile = false;
      }

      if (built.data && built.data_size > 0) {
        dtTileRef ref = 0u;
        const dtStatus st =
            impl_->mesh->addTile(built.data, built.data_size, DT_TILE_FREE_DATA, 0u, &ref);
        if (dtStatusSucceed(st)) {
          built.data = nullptr; /* ownership transferred to dtNavMesh */
          built.data_size = 0;
          rec.has_tile = true;
          ++impl_->active_tile_count;
        } else {
          MOSAIC_LOG_WARN(logcat::LogAI,
                          "Adding navmesh tile ({}, {}) failed; agents cannot path through it",
                          built.tx, built.ty);
        }
      }

      rec.built_gen = built.generation;
      committed_coords.push_back(coord);
      ++committed;
    }

    if (committed > 0u) {
      const u64 next_ver = impl_->nav_version.load(std::memory_order_relaxed) + 1u;
      for (const NavTileCoord &c : committed_coords)
        impl_->StoreTileVersion(c.x, c.y, next_ver);
      impl_->nav_version.store(next_ver, std::memory_order_release);
    }
  }
  return committed;
}

u32 TiledNavMesh::Pump(u32 max_dispatch, u32 max_commits) {
  const u32 committed = CommitCompletedTiles(max_commits);
  (void)DispatchDirtyTiles(max_dispatch);
  return committed;
}

void TiledNavMesh::FlushPendingBuilds() {
  if (!impl_)
    return;
  for (;;) {
    (void)DispatchDirtyTiles(U32_MAX);
    impl_->build_counter.Wait();
    (void)CommitCompletedTiles(U32_MAX);
    std::lock_guard lock(impl_->state_mutex);
    if (impl_->dirty_queue.empty() && impl_->in_flight_jobs.load(std::memory_order_acquire) == 0u)
      break;
  }
}

void TiledNavMesh::RebuildAllSync() {
  if (!impl_)
    return;
  MarkAllTilesDirty();
  FlushPendingBuilds();
}

NavPathStatus TiledNavMesh::FindPathEx(glm::vec3 start, glm::vec3 end,
                                       std::vector<glm::vec3> &out_path,
                                       const NavQueryFilter &filter) const {
  out_path.clear();
  if (!impl_)
    return NavPathStatus::Unreachable;

  std::shared_lock mesh_lock(impl_->mesh_mutex);
  Impl::ScopedQuery scoped(impl_.get());
  if (!scoped.query)
    return NavPathStatus::Unreachable;

  const dtQueryFilter df = MakeDetourFilter(filter);
  const glm::vec3 offset = impl_->offset;
  const f32 spos[3] = {start.x + offset.x, start.y + offset.y, start.z + offset.z};
  const f32 epos[3] = {end.x + offset.x, end.y + offset.y, end.z + offset.z};

  dtPolyRef start_ref = 0u, end_ref = 0u;
  f32 snear[3] = {}, enear[3] = {};
  scoped.query->findNearestPoly(spos, kSnapHalfExtents, &df, &start_ref, snear);
  scoped.query->findNearestPoly(epos, kSnapHalfExtents, &df, &end_ref, enear);
  if (!start_ref || !end_ref)
    return NavPathStatus::Unreachable;

  dtPolyRef polys[kMaxPathPolys] = {};
  i32 npolys = 0;
  const dtStatus path_status =
      scoped.query->findPath(start_ref, end_ref, snear, enear, &df, polys, &npolys, kMaxPathPolys);
  if (dtStatusFailed(path_status) || npolys == 0)
    return NavPathStatus::Unreachable;

  const bool is_partial =
      (polys[npolys - 1] != end_ref) || dtStatusDetail(path_status, DT_PARTIAL_RESULT);

  f32 target[3] = {};
  dtVcopy(target, enear);
  if (polys[npolys - 1] != end_ref)
    scoped.query->closestPointOnPoly(polys[npolys - 1], enear, target, nullptr);

  f32 straight[kMaxPathPolys * 3] = {};
  u8 straight_flags[kMaxPathPolys] = {};
  dtPolyRef straight_refs[kMaxPathPolys] = {};
  i32 nstraight = 0;
  scoped.query->findStraightPath(snear, target, polys, npolys, straight, straight_flags,
                                 straight_refs, &nstraight, kMaxPathPolys, 0);

  out_path.reserve(static_cast<std::size_t>(nstraight));
  for (i32 i = 0; i < nstraight; ++i)
    out_path.push_back(glm::vec3(straight[i * 3], straight[i * 3 + 1], straight[i * 3 + 2]) -
                       offset);
  if (nstraight <= 0)
    return NavPathStatus::Unreachable;
  return is_partial ? NavPathStatus::Partial : NavPathStatus::Complete;
}

bool TiledNavMesh::FindPath(glm::vec3 start, glm::vec3 end, std::vector<glm::vec3> &out_path,
                            const NavQueryFilter &filter) const {
  return FindPathEx(start, end, out_path, filter) != NavPathStatus::Unreachable;
}

bool TiledNavMesh::FindDetailedPath(glm::vec3 start, glm::vec3 end,
                                    std::vector<NavPathPoint> &out_path,
                                    const NavQueryFilter &filter) const {
  out_path.clear();
  if (!impl_)
    return false;

  std::shared_lock mesh_lock(impl_->mesh_mutex);
  Impl::ScopedQuery scoped(impl_.get());
  if (!scoped.query)
    return false;

  const dtQueryFilter df = MakeDetourFilter(filter);
  const glm::vec3 offset = impl_->offset;
  const f32 spos[3] = {start.x + offset.x, start.y + offset.y, start.z + offset.z};
  const f32 epos[3] = {end.x + offset.x, end.y + offset.y, end.z + offset.z};

  dtPolyRef start_ref = 0u, end_ref = 0u;
  f32 snear[3] = {}, enear[3] = {};
  scoped.query->findNearestPoly(spos, kSnapHalfExtents, &df, &start_ref, snear);
  scoped.query->findNearestPoly(epos, kSnapHalfExtents, &df, &end_ref, enear);
  if (!start_ref || !end_ref)
    return false;

  dtPolyRef polys[kMaxPathPolys] = {};
  i32 npolys = 0;
  scoped.query->findPath(start_ref, end_ref, snear, enear, &df, polys, &npolys, kMaxPathPolys);
  if (npolys == 0)
    return false;

  f32 target[3] = {};
  dtVcopy(target, enear);
  if (polys[npolys - 1] != end_ref)
    scoped.query->closestPointOnPoly(polys[npolys - 1], enear, target, nullptr);

  f32 straight[kMaxPathPolys * 3] = {};
  u8 straight_flags[kMaxPathPolys] = {};
  dtPolyRef straight_refs[kMaxPathPolys] = {};
  i32 nstraight = 0;
  scoped.query->findStraightPath(snear, target, polys, npolys, straight, straight_flags,
                                 straight_refs, &nstraight, kMaxPathPolys,
                                 DT_STRAIGHTPATH_AREA_CROSSINGS);

  out_path.reserve(static_cast<std::size_t>(nstraight));
  for (i32 i = 0; i < nstraight; ++i) {
    NavPathPoint pt;
    pt.position = glm::vec3(straight[i * 3], straight[i * 3 + 1], straight[i * 3 + 2]) - offset;
    pt.is_off_mesh = (straight_flags[i] & DT_STRAIGHTPATH_OFFMESH_CONNECTION) != 0u;
    if (straight_refs[i] != 0u) {
      const dtMeshTile *tile = nullptr;
      const dtPoly *poly = nullptr;
      if (dtStatusSucceed(impl_->mesh->getTileAndPolyByRef(straight_refs[i], &tile, &poly))) {
        pt.area = static_cast<NavArea>(poly->getArea());
        if (pt.is_off_mesh) {
          if (const dtOffMeshConnection *con =
                  impl_->mesh->getOffMeshConnectionByRef(straight_refs[i])) {
            pt.off_mesh_user_id = con->userId;
          }
        }
      }
    }
    out_path.push_back(pt);
  }
  return nstraight > 0;
}

bool TiledNavMesh::FindNearestPoint(glm::vec3 point, glm::vec3 half_extents, glm::vec3 &out_point,
                                    const NavQueryFilter &filter) const {
  if (!impl_)
    return false;
  std::shared_lock mesh_lock(impl_->mesh_mutex);
  Impl::ScopedQuery scoped(impl_.get());
  if (!scoped.query)
    return false;

  const dtQueryFilter df = MakeDetourFilter(filter);
  const glm::vec3 local = point + impl_->offset;
  const f32 pos[3] = {local.x, local.y, local.z};
  const f32 ext[3] = {half_extents.x, half_extents.y, half_extents.z};
  dtPolyRef ref = 0u;
  f32 near[3]{};
  scoped.query->findNearestPoly(pos, ext, &df, &ref, near);
  if (!ref)
    return false;
  out_point = glm::vec3(near[0], near[1], near[2]) - impl_->offset;
  return true;
}

bool TiledNavMesh::Raycast(glm::vec3 start, glm::vec3 end, NavRaycastHit *out_hit,
                           const NavQueryFilter &filter) const {
  if (out_hit) {
    *out_hit = NavRaycastHit{};
  }
  if (!impl_ || !IsFiniteVec3(start) || !IsFiniteVec3(end)) {
    if (out_hit) {
      out_hit->t = 0.0f;
      out_hit->hit_point = start;
      out_hit->hit = true;
    }
    return true;
  }

  std::shared_lock mesh_lock(impl_->mesh_mutex);
  Impl::ScopedQuery scoped(impl_.get());
  if (!scoped.query) {
    if (out_hit) {
      out_hit->t = 0.0f;
      out_hit->hit_point = start;
      out_hit->hit = true;
    }
    return true;
  }

  const dtQueryFilter df = MakeDetourFilter(filter);
  const glm::vec3 offset = impl_->offset;
  const f32 spos[3] = {start.x + offset.x, start.y + offset.y, start.z + offset.z};
  const f32 epos[3] = {end.x + offset.x, end.y + offset.y, end.z + offset.z};

  dtPolyRef start_ref = 0u;
  f32 snear[3] = {};
  scoped.query->findNearestPoly(spos, kSnapHalfExtents, &df, &start_ref, snear);
  if (!start_ref) {
    if (out_hit) {
      out_hit->t = 0.0f;
      out_hit->hit_point = start;
      out_hit->hit = true;
    }
    return true;
  }

  f32 t = 0.0f;
  f32 hit_normal[3] = {};
  dtPolyRef path[kMaxPathPolys] = {};
  i32 npath = 0;
  const dtStatus st = scoped.query->raycast(start_ref, snear, epos, &df, &t, hit_normal, path,
                                            &npath, kMaxPathPolys);
  if (dtStatusFailed(st)) {
    if (out_hit) {
      out_hit->t = 0.0f;
      out_hit->hit_point = start;
      out_hit->hit = true;
    }
    return true;
  }

  /* Detour sets t >= 1.0f (specifically FLT_MAX) when no boundary edge is hit. */
  if (t < 1.0f) {
    const f32 clamped_t = std::clamp(t, 0.0f, 1.0f);
    if (out_hit) {
      out_hit->t = clamped_t;
      out_hit->hit_point = start + (end - start) * clamped_t;
      out_hit->hit_normal = {hit_normal[0], hit_normal[1], hit_normal[2]};
      out_hit->hit = true;
    }
    return true;
  }

  if (out_hit) {
    out_hit->t = 1.0f;
    out_hit->hit_point = end;
    out_hit->hit_normal = {0.0f, 0.0f, 0.0f};
    out_hit->hit = false;
  }
  return false;
}

bool TiledNavMesh::MoveAlongSurface(glm::vec3 start, glm::vec3 end, glm::vec3 &out_pos,
                                    const NavQueryFilter &filter) const {
  if (!impl_ || !IsFiniteVec3(start) || !IsFiniteVec3(end))
    return false;

  std::shared_lock mesh_lock(impl_->mesh_mutex);
  Impl::ScopedQuery scoped(impl_.get());
  if (!scoped.query)
    return false;

  const dtQueryFilter df = MakeDetourFilter(filter);
  const glm::vec3 offset = impl_->offset;
  const f32 spos[3] = {start.x + offset.x, start.y + offset.y, start.z + offset.z};
  const f32 epos[3] = {end.x + offset.x, end.y + offset.y, end.z + offset.z};

  dtPolyRef start_ref = 0u;
  f32 snear[3] = {};
  scoped.query->findNearestPoly(spos, kSnapHalfExtents, &df, &start_ref, snear);
  if (!start_ref) {
    /* Fallback: pull back onto nearest valid polygon near `end`. */
    dtPolyRef end_ref = 0u;
    f32 enear[3] = {};
    scoped.query->findNearestPoly(epos, kSnapHalfExtents, &df, &end_ref, enear);
    if (!end_ref)
      return false;
    out_pos = glm::vec3(enear[0], enear[1], enear[2]) - offset;
    return true;
  }

  constexpr i32 kMaxVisited = 16;
  f32 result_pos[3] = {};
  dtPolyRef visited[kMaxVisited] = {};
  i32 nvisited = 0;
  const dtStatus st = scoped.query->moveAlongSurface(start_ref, snear, epos, &df, result_pos,
                                                     visited, &nvisited, kMaxVisited);
  if (dtStatusFailed(st)) {
    out_pos = glm::vec3(snear[0], snear[1], snear[2]) - offset;
    return true;
  }

  const dtPolyRef final_ref = (nvisited > 0) ? visited[nvisited - 1] : start_ref;
  f32 poly_h = result_pos[1];
  if (dtStatusSucceed(scoped.query->getPolyHeight(final_ref, result_pos, &poly_h))) {
    result_pos[1] = poly_h;
  }
  out_pos = glm::vec3(result_pos[0], result_pos[1], result_pos[2]) - offset;
  return true;
}

u64 TiledNavMesh::TileVersion(i32 tx, i32 ty) const noexcept {
  return impl_ ? impl_->LoadTileVersion(tx, ty) : 0u;
}

bool TiledNavMesh::IsPathAffectedByEdits(std::span<const glm::vec3> path, u32 start_index,
                                         u64 since_version) const noexcept {
  if (!impl_ || start_index >= path.size())
    return false;
  if (impl_->nav_version.load(std::memory_order_acquire) <= since_version)
    return false;

  const auto check_tile = [&](i32 tx, i32 ty) noexcept -> bool {
    return impl_->LoadTileVersion(tx, ty) > since_version;
  };

  NavTileCoord prev = impl_->WorldToTile(path[start_index] + impl_->offset);
  if (check_tile(prev.x, prev.y))
    return true;

  for (std::size_t i = static_cast<std::size_t>(start_index) + 1u; i < path.size(); ++i) {
    const NavTileCoord cur = impl_->WorldToTile(path[i] + impl_->offset);
    const i32 x0 = std::max(0, std::min(prev.x, cur.x));
    const i32 x1 = std::min(impl_->tile_count_x - 1, std::max(prev.x, cur.x));
    const i32 y0 = std::max(0, std::min(prev.y, cur.y));
    const i32 y1 = std::min(impl_->tile_count_y - 1, std::max(prev.y, cur.y));
    for (i32 ty = y0; ty <= y1; ++ty) {
      for (i32 tx = x0; tx <= x1; ++tx) {
        if (check_tile(tx, ty))
          return true;
      }
    }
    prev = cur;
  }
  return false;
}

void TiledNavMesh::DebugTriangles(std::vector<glm::vec3> &out_verts,
                                  std::vector<u32> &out_indices) const {
  out_verts.clear();
  out_indices.clear();
  if (!impl_)
    return;
  std::shared_lock mesh_lock(impl_->mesh_mutex);
  const dtNavMesh *nm = impl_->mesh;
  if (!nm)
    return;

  for (i32 ti = 0; ti < nm->getMaxTiles(); ++ti) {
    const dtMeshTile *tile = nm->getTile(ti);
    if (!tile || !tile->header)
      continue;
    for (i32 pi = 0; pi < tile->header->polyCount; ++pi) {
      const dtPoly &poly = tile->polys[pi];
      if (poly.getType() == DT_POLYTYPE_OFFMESH_CONNECTION)
        continue;
      const u32 base = static_cast<u32>(out_verts.size());
      const i32 nv = static_cast<i32>(poly.vertCount);
      for (i32 v = 0; v < nv; ++v) {
        const f32 *p = &tile->verts[poly.verts[v] * 3];
        out_verts.push_back(glm::vec3(p[0], p[1], p[2]) - impl_->offset);
      }
      for (i32 v = 2; v < nv; ++v) {
        out_indices.push_back(base);
        out_indices.push_back(base + static_cast<u32>(v - 1));
        out_indices.push_back(base + static_cast<u32>(v));
      }
    }
  }
}

TiledNavMeshStats TiledNavMesh::GetStats() const {
  TiledNavMeshStats st{};
  if (!impl_)
    return st;
  {
    std::lock_guard lock(impl_->state_mutex);
    st.active_tiles = impl_->active_tile_count;
    st.dirty_tiles = static_cast<u32>(impl_->dirty_queue.size());
    st.off_mesh_link_count = static_cast<u32>(impl_->off_mesh_links.size());
    st.obstacle_count = static_cast<u32>(impl_->obstacles.size());
  }
  {
    std::lock_guard lock(impl_->completed_mutex);
    st.completed_pending = static_cast<u32>(impl_->completed_tiles.size());
  }
  st.in_flight_jobs = impl_->in_flight_jobs.load(std::memory_order_acquire);
  st.nav_version = impl_->nav_version.load(std::memory_order_acquire);
  return st;
}

u64 TiledNavMesh::Version() const noexcept {
  return impl_ ? impl_->nav_version.load(std::memory_order_acquire) : 0u;
}

NavTileCoord TiledNavMesh::WorldToTile(glm::vec3 p) const noexcept {
  return impl_ ? impl_->WorldToTile(p + impl_->offset) : NavTileCoord{};
}

i32 TiledNavMesh::TileCountX() const noexcept { return impl_ ? impl_->tile_count_x : 0; }
i32 TiledNavMesh::TileCountY() const noexcept { return impl_ ? impl_->tile_count_y : 0; }

} /* namespace mosaic::ai */
