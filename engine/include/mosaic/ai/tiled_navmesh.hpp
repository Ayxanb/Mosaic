#pragma once

// Incremental dynamic multi-tile Recast/Detour navmesh.
// Rebuilds dirty tiles asynchronously on JobSystem background workers, commits
// completed tiles without main-thread stalls, supports dynamic off-mesh links
// (climb/ladder/jump/door) and dynamic obstacle/area volumes, tracks per-tile
// commit versions for localized path invalidation, and serves thread-safe
// concurrent path, raycast, and surface-clamping queries via pooled query instances.
// All Recast/Detour vendor types stay strictly private inside engine/src/ai/.
//

#include <array>
#include <functional>
#include <memory>
#include <span>
#include <vector>

#include <mosaic/ai/navigation.hpp>
#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/math/aabb.hpp>
#include <mosaic/math/math.hpp>

namespace mosaic::ai {

/// Engine-owned navigation area IDs (0..63). Null (0) is unwalkable.
enum class NavArea : u8 {
  Null = 0,
  Ground = 1,
  Water = 2,
  Road = 3,
  Door = 4,
  Grass = 5,
  Jump = 6,
  Climb = 7,
  Ladder = 8,
  Custom0 = 16,
  Custom1 = 17,
  Custom2 = 18,
  Custom3 = 19,
  Walkable = 63,
};

enum class NavPolyFlags : u16 {
  None = 0,
  Walk = 1u << 0u,
  Swim = 1u << 1u,
  Door = 1u << 2u,
  Jump = 1u << 3u,
  Climb = 1u << 4u,
  Ladder = 1u << 5u,
  Disabled = 1u << 6u,
  All = 0xFFFFu,
};
MOSAIC_ENUM_CLASS_BITWISE_OPERATORS(NavPolyFlags)

enum class NavPathStatus : u8 {
  Unreachable = 0,
  Partial = 1,
  Complete = 2,
};

struct NavQueryFilter {
  static constexpr std::size_t kMaxAreas = 64u;

  NavPolyFlags include_flags = NavPolyFlags::All & ~NavPolyFlags::Disabled;
  NavPolyFlags exclude_flags = NavPolyFlags::Disabled;
  std::array<f32, kMaxAreas> area_costs = []() constexpr {
    std::array<f32, kMaxAreas> costs{};
    costs.fill(1.0f);
    return costs;
  }();

  void SetAreaCost(NavArea area, f32 cost) noexcept {
    const std::size_t idx = static_cast<std::size_t>(area);
    if (idx < kMaxAreas && cost > 0.0f)
      area_costs[idx] = cost;
  }

  [[nodiscard]] f32 GetAreaCost(NavArea area) const noexcept {
    const std::size_t idx = static_cast<std::size_t>(area);
    return idx < kMaxAreas ? area_costs[idx] : 1.0f;
  }
};

using NavOffMeshLinkId = u32;
using NavObstacleId = u32;

inline constexpr NavOffMeshLinkId kInvalidNavOffMeshLinkId = U32_MAX;
inline constexpr NavObstacleId kInvalidNavObstacleId = U32_MAX;

/// Dynamic point-to-point navigation connection (ladder, climb, jump, door).
struct NavOffMeshLink {
  glm::vec3 start{0.0f};
  glm::vec3 end{0.0f};
  f32 radius = 0.6f;
  bool bidirectional = true;
  NavArea area = NavArea::Climb;
  NavPolyFlags flags = NavPolyFlags::Climb;
  u32 user_id = 0u;
  bool enabled = true;
};

enum class NavObstacleShape : u8 {
  Box = 0,
  Cylinder = 1,
};

/// Cuts a hole (area Null) or changes the area cost inside a volume. Box uses `box`; Cylinder uses
/// `center` as its base, `radius` and `height`.
struct NavObstacle {
  NavObstacleShape shape = NavObstacleShape::Box;
  world::AABB box{};
  glm::vec3 center{0.0f};
  f32 radius = 1.0f;
  f32 height = 2.0f;
  NavArea area = NavArea::Null;
};

struct NavTileCoord {
  i32 x = 0;
  i32 y = 0;

  constexpr bool operator==(const NavTileCoord &) const noexcept = default;
};

struct NavTileGeometry {
  std::vector<glm::vec3> vertices;
  std::vector<u32> indices;
};

/// Supplies the triangles overlapping `tile_bounds`, which includes the border padding. Called on
/// the thread that dispatches dirty tiles.
using NavGeometryProvider = std::function<void(const world::AABB &tile_bounds, NavTileGeometry &)>;

/// Rich waypoint returned by FindDetailedPath so agents detect off-mesh traversal.
struct NavPathPoint {
  glm::vec3 position{0.0f};
  NavArea area = NavArea::Ground;
  u32 off_mesh_user_id = 0u;
  bool is_off_mesh = false;
};

/// Result of a navmesh segment raycast.
struct NavRaycastHit {
  f32 t = 1.0f; // [0, 1] fraction along start->end; >= 1.0f means clear
  glm::vec3 hit_point{0.0f};
  glm::vec3 hit_normal{0.0f};
  bool hit = false;
};

struct TiledNavMeshConfig {
  /// The ecs::World::Origin() that world_bounds, and all positions before SetOrigin(), refer to.
  glm::dvec3 origin{0.0};
  world::AABB world_bounds{.min = {-64.0f, -16.0f, -64.0f}, .max = {64.0f, 48.0f, 64.0f}};
  i32 tile_size = 32; // voxels per tile edge
  u32 max_tiles = 1024u;
  u32 max_polys_per_tile = 1024u;
  u32 max_concurrent_tile_jobs = 4u;
  NavMeshBuildConfig build{};
};

struct TiledNavMeshStats {
  u32 active_tiles = 0u;
  u32 dirty_tiles = 0u;
  u32 in_flight_jobs = 0u;
  u32 completed_pending = 0u;
  u64 nav_version = 0u;
  u32 off_mesh_link_count = 0u;
  u32 obstacle_count = 0u;
};

/// Move-only tiled navmesh. Edits mark tiles dirty, background jobs rebuild them and
/// CommitCompletedTiles swaps them in. Members are internally locked, so queries are safe from
/// workers during builds; SetOrigin(), moving or destroying it is not. A default-constructed or
/// moved-from mesh ignores edits and finds nothing.
class TiledNavMesh {
public:
  MOSAIC_AI_API TiledNavMesh() noexcept;
  MOSAIC_AI_API ~TiledNavMesh();
  MOSAIC_AI_API TiledNavMesh(TiledNavMesh &&other) noexcept;
  MOSAIC_AI_API TiledNavMesh &operator=(TiledNavMesh &&other) noexcept;
  TiledNavMesh(const TiledNavMesh &) = delete;
  TiledNavMesh &operator=(const TiledNavMesh &) = delete;

  [[nodiscard]] MOSAIC_AI_API static Result<TiledNavMesh> Create(const TiledNavMeshConfig &cfg);

  [[nodiscard]] bool IsValid() const noexcept { return impl_ != nullptr; }

  /// Every position passed in or handed out from now on refers to this ecs::World::Origin().
  /// Nothing is rebuilt. NavigationSystem keeps it up to date.
  MOSAIC_AI_API void SetOrigin(const glm::dvec3 &origin) noexcept;

  /// Sets the geometry source, replacing static geometry. Does not mark tiles dirty.
  MOSAIC_AI_API void SetGeometryProvider(NavGeometryProvider provider);
  /// Uses these triangles instead of a provider; triangles with out-of-range indices are skipped.
  /// Does not mark tiles dirty.
  MOSAIC_AI_API void SetStaticGeometry(std::vector<glm::vec3> vertices, std::vector<u32> indices);

  /// Queues tiles for rebuild.
  MOSAIC_AI_API void MarkTileDirty(i32 tx, i32 ty);
  MOSAIC_AI_API void MarkBoundsDirty(const world::AABB &bounds);
  MOSAIC_AI_API void MarkAllTilesDirty();

  /// Link and obstacle edits mark the affected tiles dirty.
  [[nodiscard]] MOSAIC_AI_API NavOffMeshLinkId AddOffMeshLink(const NavOffMeshLink &link);
  MOSAIC_AI_API bool RemoveOffMeshLink(NavOffMeshLinkId id);
  MOSAIC_AI_API bool SetOffMeshLinkEnabled(NavOffMeshLinkId id, bool enabled);

  /// Adds a dynamic cutout or area-cost volume; marks the tiles it touches dirty.
  [[nodiscard]] MOSAIC_AI_API NavObstacleId AddObstacle(const NavObstacle &obstacle);
  MOSAIC_AI_API bool UpdateObstacle(NavObstacleId id, const NavObstacle &obstacle);
  MOSAIC_AI_API bool RemoveObstacle(NavObstacleId id);

  /// Starts background builds while fewer than `max_jobs` (0: the configured limit) are in flight.
  MOSAIC_AI_API u32 DispatchDirtyTiles(u32 max_jobs = 0u);
  /// Installs finished tiles on the calling thread and bumps the version. Returns the tiles
  /// committed.
  MOSAIC_AI_API u32 CommitCompletedTiles(u32 max_commits = U32_MAX);
  /// CommitCompletedTiles followed by DispatchDirtyTiles; returns the tiles committed.
  MOSAIC_AI_API u32 Pump(u32 max_dispatch = 0u, u32 max_commits = U32_MAX);
  /// Blocks until every dirty tile is built and committed.
  MOSAIC_AI_API void FlushPendingBuilds();
  /// Marks all tiles dirty and flushes.
  MOSAIC_AI_API void RebuildAllSync();

  /// Path between the polygons nearest the two points; Partial when the end cannot be reached.
  [[nodiscard]] MOSAIC_AI_API NavPathStatus FindPathEx(glm::vec3 start, glm::vec3 end,
                                                       std::vector<glm::vec3> &out_path,
                                                       const NavQueryFilter &filter = {}) const;

  /// True for complete and partial paths.
  [[nodiscard]] MOSAIC_AI_API bool FindPath(glm::vec3 start, glm::vec3 end,
                                            std::vector<glm::vec3> &out_path,
                                            const NavQueryFilter &filter = {}) const;

  [[nodiscard]] MOSAIC_AI_API bool FindDetailedPath(glm::vec3 start, glm::vec3 end,
                                                    std::vector<NavPathPoint> &out_path,
                                                    const NavQueryFilter &filter = {}) const;

  [[nodiscard]] MOSAIC_AI_API bool FindNearestPoint(glm::vec3 point, glm::vec3 half_extents,
                                                    glm::vec3 &out_point,
                                                    const NavQueryFilter &filter = {}) const;

  /// Casts along the navmesh surface. Returns true when a boundary blocks the segment, and also
  /// when `start` is off the mesh or the input is invalid.
  [[nodiscard]] MOSAIC_AI_API bool Raycast(glm::vec3 start, glm::vec3 end,
                                           NavRaycastHit *out_hit = nullptr,
                                           const NavQueryFilter &filter = {}) const;

  /// Moves from `start` toward `end` without leaving walkable polygons. Returns false only if no
  /// polygon is near either point.
  [[nodiscard]] MOSAIC_AI_API bool MoveAlongSurface(glm::vec3 start, glm::vec3 end,
                                                    glm::vec3 &out_pos,
                                                    const NavQueryFilter &filter = {}) const;

  /// Version at which a tile last changed; IsPathAffectedByEdits checks the tiles a path crosses
  /// from `start_index` on.
  [[nodiscard]] MOSAIC_AI_API u64 TileVersion(i32 tx, i32 ty) const noexcept;
  [[nodiscard]] MOSAIC_AI_API bool IsPathAffectedByEdits(std::span<const glm::vec3> path,
                                                         u32 start_index,
                                                         u64 since_version) const noexcept;

  MOSAIC_AI_API void DebugTriangles(std::vector<glm::vec3> &out_verts,
                                    std::vector<u32> &out_indices) const;

  [[nodiscard]] MOSAIC_AI_API TiledNavMeshStats GetStats() const;
  [[nodiscard]] MOSAIC_AI_API u64 Version() const noexcept;
  [[nodiscard]] MOSAIC_AI_API NavTileCoord WorldToTile(glm::vec3 p) const noexcept;
  [[nodiscard]] MOSAIC_AI_API i32 TileCountX() const noexcept;
  [[nodiscard]] MOSAIC_AI_API i32 TileCountY() const noexcept;

private:
  struct Impl;
  explicit TiledNavMesh(std::unique_ptr<Impl> impl) noexcept;
  std::unique_ptr<Impl> impl_;
};

} // namespace mosaic::ai
