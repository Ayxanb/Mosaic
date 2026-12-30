#include <doctest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <thread>
#include <vector>

#include <glm/geometric.hpp>

#include <mosaic/ai/tiled_navmesh.hpp>
#include <mosaic/core/jobsystem.hpp>
#include <cstring>

#include <glm/gtc/quaternion.hpp>

#include <mosaic/ai/crowd_agent.hpp>
#include <mosaic/ecs/command_buffer.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/resource_context.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/ecs/world_origin.hpp>

using namespace mosaic;
using mosaic::ai::NavArea;
using mosaic::ai::NavObstacle;
using mosaic::ai::NavObstacleShape;
using mosaic::ai::NavOffMeshLink;
using mosaic::ai::NavPathPoint;
using mosaic::ai::NavPathStatus;
using mosaic::ai::NavPolyFlags;
using mosaic::ai::NavQueryFilter;
using mosaic::ai::NavRaycastHit;
using mosaic::ai::NavTileGeometry;
using mosaic::ai::TiledNavMesh;
using mosaic::ai::TiledNavMeshConfig;
using mosaic::world::AABB;

namespace {

void AddQuad(NavTileGeometry &m, glm::vec3 a, glm::vec3 b, glm::vec3 c, glm::vec3 d) {
  const u32 base = static_cast<u32>(m.vertices.size());
  m.vertices.push_back(a);
  m.vertices.push_back(b);
  m.vertices.push_back(c);
  m.vertices.push_back(d);
  m.indices.insert(m.indices.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
}

NavTileGeometry MakeFlatFloor(f32 x0, f32 z0, f32 x1, f32 z1, f32 y) {
  NavTileGeometry m;
  AddQuad(m, {x0, y, z0}, {x0, y, z1}, {x1, y, z1}, {x1, y, z0});
  return m;
}

/* 24 x 24 units of flat ground in 4 x 4 tiles, without geometry yet. */
TiledNavMesh MakeEmptyField() {
  TiledNavMeshConfig cfg;
  cfg.world_bounds = AABB{.min = {0.0f, -2.0f, 0.0f}, .max = {24.0f, 8.0f, 24.0f}};
  cfg.tile_size = 24;
  cfg.build.cell_size = 0.3f;
  cfg.build.walkable_radius = 0.3f;
  auto created = TiledNavMesh::Create(cfg);
  REQUIRE(created.has_value());
  return std::move(*created);
}

TiledNavMesh MakeField() {
  TiledNavMesh nm = MakeEmptyField();
  NavTileGeometry floor = MakeFlatFloor(0.0f, 0.0f, 24.0f, 24.0f, 0.0f);
  nm.SetStaticGeometry(floor.vertices, floor.indices);
  nm.RebuildAllSync();
  return nm;
}

/* A box from x0 to x1 and z0 to z1 that is higher than an agent. */
NavObstacle MakeBox(f32 x0, f32 x1, f32 z0, f32 z1, NavArea area = NavArea::Null) {
  return {.shape = NavObstacleShape::Box,
          .box = AABB{.min = {x0, -1.0f, z0}, .max = {x1, 3.0f, z1}},
          .area = area};
}

} /* namespace */

TEST_CASE("TiledNavMesh rejects invalid configuration cleanly") {
  TiledNavMeshConfig bad;
  bad.build.cell_size = 0.0f;
  auto res = TiledNavMesh::Create(bad);
  CHECK_FALSE(res.has_value());
}

TEST_CASE("TiledNavMesh keeps the committed tile when a queued edit supersedes "
          "a build") {
  TiledNavMeshConfig cfg;
  cfg.world_bounds = AABB{.min = {0.0f, -2.0f, 0.0f}, .max = {8.0f, 8.0f, 8.0f}};
  cfg.tile_size = 32;
  const auto floor = MakeFlatFloor(0.0f, 0.0f, 8.0f, 8.0f, 0.0f);
  auto mesh = TiledNavMesh::Create(cfg);
  REQUIRE(mesh);
  mesh->SetStaticGeometry(floor.vertices, floor.indices);
  mesh->RebuildAllSync();
  const u64 version = mesh->Version();
  REQUIRE(mesh->GetStats().active_tiles == 1);

  mesh->SetStaticGeometry({}, {});
  mesh->MarkTileDirty(0, 0);
  REQUIRE(mesh->DispatchDirtyTiles() == 1);
  mesh->SetStaticGeometry(floor.vertices, floor.indices);
  mesh->MarkTileDirty(0, 0);
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (mesh->GetStats().completed_pending == 0 && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  REQUIRE(mesh->GetStats().completed_pending == 1);
  CHECK(mesh->CommitCompletedTiles() == 0);
  CHECK(mesh->Version() == version);
  CHECK(mesh->GetStats().active_tiles == 1);

  mesh->FlushPendingBuilds();
  CHECK(mesh->Version() == version + 1);
  CHECK(mesh->GetStats().active_tiles == 1);
}

TEST_CASE("TiledNavMesh stitches cross-tile paths and supports dynamic "
          "obstacles & area costs") {
  TiledNavMeshConfig cfg;
  cfg.world_bounds = AABB{.min = {0.0f, -2.0f, 0.0f}, .max = {24.0f, 8.0f, 24.0f}};
  cfg.tile_size = 24; /* 24 * 0.3 = 7.2 world units -> 4x4 tiles */
  cfg.build.cell_size = 0.3f;
  cfg.build.walkable_radius = 0.3f;

  auto created = TiledNavMesh::Create(cfg);
  REQUIRE(created.has_value());
  TiledNavMesh nm = std::move(*created);
  CHECK(nm.TileCountX() >= 3);
  CHECK(nm.TileCountY() >= 3);

  NavTileGeometry floor = MakeFlatFloor(0.0f, 0.0f, 24.0f, 24.0f, 0.0f);
  nm.SetStaticGeometry(floor.vertices, floor.indices);
  nm.RebuildAllSync();

  const auto stats = nm.GetStats();
  CHECK(stats.active_tiles >= 9u);
  CHECK(stats.nav_version >= 1u);

  /* Seamless cross-tile path from corner to corner. */
  std::vector<glm::vec3> path;
  REQUIRE(nm.FindPath({2.0f, 0.0f, 2.0f}, {22.0f, 0.0f, 22.0f}, path));
  CHECK(path.size() >= 2u);
  CHECK(glm::length(path.back() - glm::vec3{22.0f, 0.0f, 22.0f}) < 1.5f);

  /* Add a dynamic box obstacle slicing through the middle (x in [11, 13], z in
   * [0, 24]). */
  const u64 ver_before = nm.Version();
  const auto obs_id = nm.AddObstacle(NavObstacle{
      .shape = NavObstacleShape::Box,
      .box = AABB{.min = {11.0f, -1.0f, -1.0f}, .max = {13.0f, 3.0f, 25.0f}},
      .area = NavArea::Null,
  });
  CHECK(nm.GetStats().dirty_tiles > 0u);
  nm.FlushPendingBuilds();
  CHECK(nm.Version() > ver_before);

  /* Wall cuts world in half - target across wall is unreachable (partial path
   * stops before x=11). */
  REQUIRE(nm.FindPath({3.0f, 0.0f, 12.0f}, {20.0f, 0.0f, 12.0f}, path));
  CHECK(path.back().x < 11.5f);

  /* Remove obstacle -> only affected tiles rebuild and path reconnects! */
  REQUIRE(nm.RemoveObstacle(obs_id));
  nm.FlushPendingBuilds();
  REQUIRE(nm.FindPath({3.0f, 0.0f, 12.0f}, {20.0f, 0.0f, 12.0f}, path));
  CHECK(path.back().x > 19.0f);
}

TEST_CASE("TiledNavMesh dynamic off-mesh links connect disconnected upper "
          "platforms") {
  TiledNavMeshConfig cfg;
  cfg.world_bounds = AABB{.min = {0.0f, -2.0f, 0.0f}, .max = {20.0f, 10.0f, 12.0f}};
  cfg.tile_size = 32;
  cfg.build.cell_size = 0.3f;
  cfg.build.walkable_radius = 0.3f;

  auto created = TiledNavMesh::Create(cfg);
  REQUIRE(created.has_value());
  TiledNavMesh nm = std::move(*created);

  /* Two disconnected platforms: ground at y=0 (x in [0, 8]) and upper deck at
   * y=4 (x in [11, 20]). */
  NavTileGeometry geom;
  AddQuad(geom, {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 12.0f}, {8.0f, 0.0f, 12.0f}, {8.0f, 0.0f, 0.0f});
  AddQuad(geom, {11.0f, 4.0f, 0.0f}, {11.0f, 4.0f, 12.0f}, {20.0f, 4.0f, 12.0f},
          {20.0f, 4.0f, 0.0f});
  nm.SetStaticGeometry(geom.vertices, geom.indices);
  nm.RebuildAllSync();

  /* Without a ladder/off-mesh link, cannot reach the upper platform. */
  std::vector<glm::vec3> path;
  REQUIRE(nm.FindPath({3.0f, 0.0f, 6.0f}, {16.0f, 4.0f, 6.0f}, path));
  CHECK(path.back().y < 1.0f);

  /* Add a bidirectional ladder off-mesh link spanning the gap & height
   * difference. */
  constexpr u32 kLadderUserId = 4242u;
  const auto link_id = nm.AddOffMeshLink(NavOffMeshLink{
      .start = {7.0f, 0.0f, 6.0f},
      .end = {12.0f, 4.0f, 6.0f},
      .radius = 1.0f,
      .bidirectional = true,
      .area = NavArea::Ladder,
      .flags = NavPolyFlags::Ladder,
      .user_id = kLadderUserId,
  });
  nm.FlushPendingBuilds();

  std::vector<NavPathPoint> detailed;
  REQUIRE(nm.FindDetailedPath({3.0f, 0.0f, 6.0f}, {16.0f, 4.0f, 6.0f}, detailed));
  CHECK(detailed.back().position.y == doctest::Approx(4.0f).epsilon(0.5f));
  bool saw_ladder = false;
  for (const NavPathPoint &pt : detailed) {
    if (pt.is_off_mesh && pt.off_mesh_user_id == kLadderUserId)
      saw_ladder = true;
  }
  CHECK(saw_ladder);

  /* Agents excluding NavPolyFlags::Ladder cannot traverse the ladder. */
  NavQueryFilter no_ladder;
  no_ladder.exclude_flags = NavPolyFlags::Disabled | NavPolyFlags::Ladder;
  REQUIRE(nm.FindPath({3.0f, 0.0f, 6.0f}, {16.0f, 4.0f, 6.0f}, path, no_ladder));
  CHECK(path.back().y < 1.0f);

  /* Disabling or removing the link disconnects the upper deck again. */
  REQUIRE(nm.RemoveOffMeshLink(link_id));
  nm.FlushPendingBuilds();
  REQUIRE(nm.FindPath({3.0f, 0.0f, 6.0f}, {16.0f, 4.0f, 6.0f}, path));
  CHECK(path.back().y < 1.0f);
}

TEST_CASE("Agents walk across an off-mesh link, alone and in a crowd") {
  for (const bool in_crowd : {false, true}) {
    CAPTURE(in_crowd);
    TiledNavMeshConfig cfg;
    cfg.world_bounds = AABB{.min = {0.0f, -2.0f, 0.0f}, .max = {20.0f, 10.0f, 12.0f}};
    cfg.tile_size = 32;
    cfg.build.cell_size = 0.3f;
    cfg.build.walkable_radius = 0.3f;
    auto created = TiledNavMesh::Create(cfg);
    REQUIRE(created.has_value());
    NavTileGeometry geom;
    AddQuad(geom, {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 12.0f}, {8.0f, 0.0f, 12.0f}, {8.0f, 0.0f, 0.0f});
    AddQuad(geom, {11.0f, 4.0f, 0.0f}, {11.0f, 4.0f, 12.0f}, {20.0f, 4.0f, 12.0f},
            {20.0f, 4.0f, 0.0f});
    created->SetStaticGeometry(geom.vertices, geom.indices);
    REQUIRE(created->AddOffMeshLink({.start = {7.0f, 0.0f, 6.0f},
                                     .end = {12.0f, 4.0f, 6.0f},
                                     .area = NavArea::Jump,
                                     .flags = NavPolyFlags::Jump}) !=
            mosaic::ai::kInvalidNavOffMeshLinkId);
    created->RebuildAllSync();

    ecs::World world;
    ecs::ResourceContext resources;
    resources.Add<TiledNavMesh>(mosaic::kEngineModuleId, std::move(*created));
    const ecs::Entity e = world.Create();
    ecs::AddTransform(world, e).position = {3.0f, 0.0f, 6.0f};
    world.Add<mosaic::ai::NavMeshAgentComponent>(e).SetTarget({16.0f, 4.0f, 6.0f});
    if (in_crowd) {
      world.Add<mosaic::ai::CrowdAgentComponent>(e);
    }

    mosaic::ai::NavigationSystem navigation;
    mosaic::ai::CrowdAvoidanceSystem crowd;
    ecs::CommandBuffer commands;
    for (u32 step = 0u; step < 400u; ++step) {
      ecs::SystemContext ctx{&world, commands, resources, 0.016f, 0.016f, 1.0f, 1u};
      navigation.Execute(ctx);
      crowd.Execute(ctx);
      if (step == 100u) { /* on the link: the new target must wait for the landing */
        world.Get<mosaic::ai::NavMeshAgentComponent>(e).SetTarget({17.0f, 4.0f, 6.0f});
      }
    }
    const glm::vec3 end = world.Get<ecs::TransformComponent>(e).position;
    CHECK(end.x == doctest::Approx(17.0f).epsilon(0.05));
    CHECK(end.y == doctest::Approx(4.0f).epsilon(0.1));
  }
}

TEST_CASE("TiledNavMesh serves 200 concurrent parallel path queries safely") {
  TiledNavMeshConfig cfg;
  cfg.world_bounds = AABB{.min = {0.0f, -2.0f, 0.0f}, .max = {24.0f, 6.0f, 24.0f}};
  cfg.tile_size = 24;
  cfg.build.cell_size = 0.3f;
  cfg.build.walkable_radius = 0.3f;

  auto created = TiledNavMesh::Create(cfg);
  REQUIRE(created.has_value());
  TiledNavMesh nm = std::move(*created);
  NavTileGeometry floor = MakeFlatFloor(0.0f, 0.0f, 24.0f, 24.0f, 0.0f);
  nm.SetStaticGeometry(floor.vertices, floor.indices);
  nm.RebuildAllSync();

  std::atomic<u32> successes{0u};
  jobsystem::ParallelFor(0u, 200u, 8u, [&](u32 i) {
    const f32 z = 2.0f + static_cast<f32>(i % 20u);
    std::vector<glm::vec3> path;
    if (nm.FindPath({2.0f, 0.0f, z}, {22.0f, 0.0f, 24.0f - z}, path) && path.size() >= 2u)
      successes.fetch_add(1u, std::memory_order_relaxed);
  });

  CHECK(successes.load() == 200u);
}

TEST_CASE("NavigationSystem auto-pumps dirty TiledNavMesh tiles without manual polling") {
  TiledNavMeshConfig cfg;
  cfg.world_bounds = AABB{.min = {0.0f, -2.0f, 0.0f}, .max = {16.0f, 6.0f, 16.0f}};
  cfg.tile_size = 32;
  cfg.build.cell_size = 0.3f;
  cfg.build.walkable_radius = 0.3f;

  auto created = TiledNavMesh::Create(cfg);
  REQUIRE(created.has_value());
  TiledNavMesh nm = std::move(*created);
  NavTileGeometry floor = MakeFlatFloor(0.0f, 0.0f, 16.0f, 16.0f, 0.0f);
  nm.SetStaticGeometry(floor.vertices, floor.indices);
  nm.MarkAllTilesDirty();
  REQUIRE(nm.GetStats().active_tiles == 0u);
  REQUIRE(nm.GetStats().dirty_tiles > 0u);

  ecs::World world;
  ecs::ResourceContext resources;
  resources.Add<TiledNavMesh>(mosaic::kEngineModuleId, std::move(nm));

  const ecs::Entity agent_ent = world.Create();
  auto &tr = ecs::AddTransform(world, agent_ent);
  tr.position = {2.0f, 0.0f, 2.0f};
  auto &agent = world.Add<mosaic::ai::NavMeshAgentComponent>(agent_ent);
  agent.SetTarget({14.0f, 0.0f, 14.0f});

  mosaic::ai::NavigationSystem nav_sys;
  nav_sys.auto_pump_navmesh = true;
  nav_sys.max_tile_dispatches_per_frame = 4u;
  nav_sys.max_tile_commits_per_frame = 4u;

  ecs::CommandBuffer commands;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  bool built_and_pathed = false;
  while (std::chrono::steady_clock::now() < deadline) {
    ecs::SystemContext ctx{&world, commands, resources, 0.016f, 0.016f, 1.0f, 1u};
    nav_sys.Execute(ctx);
    const auto *mesh = resources.TryGet<TiledNavMesh>();
    const auto &ag = world.GetConst<mosaic::ai::NavMeshAgentComponent>(agent_ent);
    if (mesh && mesh->GetStats().active_tiles > 0u && !ag.path.empty() && !ag.needs_repath) {
      built_and_pathed = true;
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  CHECK(built_and_pathed);
}

TEST_CASE(
    "PerceptionSystem enforces line-of-sight occlusion via raycast hook and navmesh fallback") {
  /* Part A: Custom injectable physics-style raycast hook. */
  {
    ecs::World world;
    ecs::ResourceContext resources;
    const ecs::Entity observer = world.Create();
    auto &obs_tr = ecs::AddTransform(world, observer);
    obs_tr.position = {2.0f, 0.0f, 10.0f};
    /* Local forward is -Z; rotate -90 deg around +Y so forward faces +X. */
    obs_tr.rotation = glm::angleAxis(-1.57079632679f, glm::vec3(0.0f, 1.0f, 0.0f));

    auto &perc = world.Add<mosaic::ai::PerceptionComponent>(observer);
    perc.sight_range = 20.0f;
    perc.sight_half_angle_rad = 0.78539816f;
    perc.hearing_range = 0.0f;
    perc.team_id = 1u;
    perc.target_team_mask = 1u << 0u;
    perc.memory_duration = 0.0f;

    const ecs::Entity target = world.Create();
    auto &tgt_tr = ecs::AddTransform(world, target);
    tgt_tr.position = {14.0f, 0.0f, 10.0f};
    auto &pt = world.Add<mosaic::ai::PerceptionTargetComponent>(target);
    pt.team_id = 0u;
    pt.noise_radius = 0.0f;
    pt.detectable = true;

    mosaic::ai::PerceptionSystem perc_sys;
    /* Wall plane at x = 8.0 blocks rays crossing x = 8.0. */
    perc_sys.los_raycast = [](const glm::vec3 &from, const glm::vec3 &to, ecs::Entity,
                              ecs::Entity) -> bool {
      return (from.x < 8.0f && to.x > 8.0f) || (from.x > 8.0f && to.x < 8.0f);
    };

    ecs::CommandBuffer commands;
    ecs::SystemContext ctx{&world, commands, resources, 0.016f, 0.016f, 1.0f, 1u};

    /* Target behind wall: must NOT be visually detected. */
    perc_sys.Execute(ctx);
    CHECK(perc.detected_target == ecs::InvalidEntity);
    CHECK_FALSE(perc.has_line_of_sight);

    /* Move target in front of wall: clear LOS must register detection. */
    world.Get<ecs::TransformComponent>(target).position = {6.0f, 0.0f, 10.0f};
    perc_sys.Execute(ctx);
    CHECK(perc.detected_target == target);
    CHECK(perc.has_line_of_sight);
  }

  /* Part B: Built-in TiledNavMesh::Raycast fallback with los_raycast unset. */
  {
    TiledNavMeshConfig cfg;
    cfg.world_bounds = AABB{.min = {0.0f, -2.0f, 0.0f}, .max = {24.0f, 8.0f, 24.0f}};
    cfg.tile_size = 24;
    cfg.build.cell_size = 0.3f;
    cfg.build.walkable_radius = 0.3f;

    auto created = TiledNavMesh::Create(cfg);
    REQUIRE(created.has_value());
    TiledNavMesh nm = std::move(*created);
    NavTileGeometry floor = MakeFlatFloor(0.0f, 0.0f, 24.0f, 24.0f, 0.0f);
    nm.SetStaticGeometry(floor.vertices, floor.indices);
    nm.RebuildAllSync();

    /* Solid unwalkable wall across the middle at x in [11, 13]. */
    (void)nm.AddObstacle(NavObstacle{
        .shape = NavObstacleShape::Box,
        .box = AABB{.min = {11.0f, -1.0f, 0.0f}, .max = {13.0f, 4.0f, 24.0f}},
        .area = NavArea::Null,
    });
    nm.FlushPendingBuilds();

    ecs::World world;
    ecs::ResourceContext resources;
    resources.Add<TiledNavMesh>(mosaic::kEngineModuleId, std::move(nm));

    const ecs::Entity observer = world.Create();
    auto &obs_tr = ecs::AddTransform(world, observer);
    obs_tr.position = {5.0f, 0.0f, 12.0f};
    obs_tr.rotation = glm::angleAxis(-1.57079632679f, glm::vec3(0.0f, 1.0f, 0.0f));

    auto &perc = world.Add<mosaic::ai::PerceptionComponent>(observer);
    perc.sight_range = 20.0f;
    perc.sight_half_angle_rad = 0.78539816f;
    perc.hearing_range = 0.0f;
    perc.team_id = 1u;
    perc.target_team_mask = 1u << 0u;
    perc.memory_duration = 0.0f;

    const ecs::Entity target = world.Create();
    auto &tgt_tr = ecs::AddTransform(world, target);
    tgt_tr.position = {19.0f, 0.0f, 12.0f};
    auto &pt = world.Add<mosaic::ai::PerceptionTargetComponent>(target);
    pt.team_id = 0u;
    pt.noise_radius = 0.0f;
    pt.detectable = true;

    mosaic::ai::PerceptionSystem perc_sys;
    ecs::CommandBuffer commands;
    ecs::SystemContext ctx{&world, commands, resources, 0.016f, 0.016f, 1.0f, 1u};

    /* Wall blocks navmesh raycast: no visual detection. */
    perc_sys.Execute(ctx);
    CHECK(perc.detected_target == ecs::InvalidEntity);
    CHECK_FALSE(perc.has_line_of_sight);

    /* Same side of wall: clear navmesh raycast detects target. */
    world.Get<ecs::TransformComponent>(target).position = {9.0f, 0.0f, 12.0f};
    perc_sys.Execute(ctx);
    CHECK(perc.detected_target == target);
    CHECK(perc.has_line_of_sight);
  }
}

TEST_CASE("Unified NavigationSystem and CrowdAvoidanceSystem keep agents separated and clamped to "
          "navmesh") {
  TiledNavMeshConfig cfg;
  cfg.world_bounds = AABB{.min = {0.0f, -2.0f, 0.0f}, .max = {20.0f, 6.0f, 20.0f}};
  cfg.tile_size = 32;
  cfg.build.cell_size = 0.3f;
  cfg.build.walkable_radius = 0.3f;

  auto created = TiledNavMesh::Create(cfg);
  REQUIRE(created.has_value());
  TiledNavMesh nm = std::move(*created);
  /* Walkable corridor: x in [0, 20], z in [6, 14]. Outside z in [6, 14] is void. */
  NavTileGeometry corridor = MakeFlatFloor(0.0f, 6.0f, 20.0f, 14.0f, 0.0f);
  nm.SetStaticGeometry(corridor.vertices, corridor.indices);
  nm.RebuildAllSync();
  REQUIRE(nm.GetStats().active_tiles > 0u);

  ecs::World world;
  ecs::ResourceContext resources;
  resources.Add<TiledNavMesh>(mosaic::kEngineModuleId, std::move(nm));

  constexpr std::size_t kAgentCount = 8u;
  constexpr f32 kAgentRadius = 0.45f;
  std::vector<ecs::Entity> entities;
  entities.reserve(kAgentCount);

  for (std::size_t i = 0u; i < kAgentCount; ++i) {
    const bool left_to_right = (i < 4u);
    const f32 z = 7.5f + static_cast<f32>(i % 4u) * 1.6f;
    const glm::vec3 start = left_to_right ? glm::vec3{2.0f, 0.0f, z} : glm::vec3{18.0f, 0.0f, z};
    const glm::vec3 goal = left_to_right ? glm::vec3{18.0f, 0.0f, z} : glm::vec3{2.0f, 0.0f, z};

    const ecs::Entity e = world.Create();
    auto &tr = ecs::AddTransform(world, e);
    tr.position = start;

    auto &nav = world.Add<mosaic::ai::NavMeshAgentComponent>(e);
    nav.speed = 3.5f;
    nav.arrive_radius = 0.35f;
    nav.SetTarget(goal);

    auto &crowd = world.Add<mosaic::ai::CrowdAgentComponent>(e);
    crowd.radius = kAgentRadius;
    crowd.max_speed = 3.5f;
    crowd.neighbor_radius = 3.0f;
    crowd.avoidance_weight = 1.0f;
    crowd.active = true;

    entities.push_back(e);
  }

  mosaic::ai::NavigationSystem nav_sys;
  mosaic::ai::CrowdAvoidanceSystem crowd_sys;
  ecs::CommandBuffer commands;

  f32 min_pair_dist = F32_MAX;
  const TiledNavMesh *mesh = resources.TryGet<TiledNavMesh>();
  REQUIRE(mesh != nullptr);

  for (u32 tick = 0u; tick < 80u; ++tick) {
    ecs::SystemContext ctx{&world, commands, resources, 0.05f, 0.05f, 1.0f, tick + 1u};
    nav_sys.Execute(ctx);
    crowd_sys.Execute(ctx);

    for (std::size_t i = 0u; i < kAgentCount; ++i) {
      const glm::vec3 pi = world.GetConst<ecs::TransformComponent>(entities[i]).position;
      REQUIRE(std::isfinite(pi.x));
      REQUIRE(std::isfinite(pi.y));
      REQUIRE(std::isfinite(pi.z));
      /* Strictly clamped inside walkable corridor bounds. */
      CHECK(pi.z >= 6.0f - 0.05f);
      CHECK(pi.z <= 14.0f + 0.05f);
      glm::vec3 nearest{0.0f};
      REQUIRE(mesh->FindNearestPoint(pi, glm::vec3(0.5f, 1.0f, 0.5f), nearest));
      CHECK(glm::length(glm::vec2(pi.x - nearest.x, pi.z - nearest.z)) <= 0.35f);

      for (std::size_t j = i + 1u; j < kAgentCount; ++j) {
        const glm::vec3 pj = world.GetConst<ecs::TransformComponent>(entities[j]).position;
        const f32 d = glm::length(glm::vec2(pj.x - pi.x, pj.z - pi.z));
        if (d < min_pair_dist)
          min_pair_dist = d;
      }
    }
  }

  /* Agents stay separated and advance substantially toward opposite ends. */
  CHECK(min_pair_dist >= kAgentRadius * 1.1f);
  for (std::size_t i = 0u; i < kAgentCount; ++i) {
    const glm::vec3 pos = world.GetConst<ecs::TransformComponent>(entities[i]).position;
    if (i < 4u) {
      CHECK(pos.x > 10.0f);
    } else {
      CHECK(pos.x < 10.0f);
    }
  }
}

TEST_CASE("TiledNavMesh::FindPathEx tells complete, partial and missing paths apart") {
  TiledNavMesh nm = MakeField();
  const glm::vec3 west{3.0f, 0.0f, 12.0f};
  const glm::vec3 middle{15.0f, 0.0f, 12.0f};
  const glm::vec3 east{22.0f, 0.0f, 12.0f};
  std::vector<glm::vec3> path;
  CHECK(nm.FindPathEx(west, east, path) == NavPathStatus::Complete);

  /* A wall between west and middle. */
  const auto wall = nm.AddObstacle(MakeBox(10.0f, 12.0f, -1.0f, 25.0f));
  nm.FlushPendingBuilds();
  CHECK(nm.FindPathEx(west, middle, path) == NavPathStatus::Partial);
  REQUIRE_FALSE(path.empty());
  CHECK(path.back().x < 10.5f);

  /* UpdateObstacle moves it between middle and east, and frees where it was. */
  REQUIRE(nm.UpdateObstacle(wall, MakeBox(17.0f, 19.0f, -1.0f, 25.0f)));
  nm.FlushPendingBuilds();
  CHECK(nm.FindPathEx(west, middle, path) == NavPathStatus::Complete);
  CHECK(nm.FindPathEx(west, east, path) == NavPathStatus::Partial);
  CHECK_FALSE(nm.UpdateObstacle(wall + 1000u, MakeBox(0.0f, 1.0f, 0.0f, 1.0f)));

  CHECK(nm.FindPathEx(west, {200.0f, 0.0f, 200.0f}, path) == NavPathStatus::Unreachable);
  CHECK(path.empty());
  CHECK(TiledNavMesh{}.FindPathEx(west, east, path) == NavPathStatus::Unreachable);
}

TEST_CASE("TiledNavMesh::Raycast stops at the edge of the walkable surface") {
  TiledNavMesh nm = MakeField();
  const glm::vec3 west{3.0f, 0.0f, 12.0f};
  const glm::vec3 east{21.0f, 0.0f, 12.0f};
  NavRaycastHit hit;
  CHECK_FALSE(nm.Raycast(west, east, &hit));
  CHECK_FALSE(hit.hit);
  CHECK(hit.t == doctest::Approx(1.0f));
  CHECK(hit.hit_point.x == doctest::Approx(east.x));

  (void)nm.AddObstacle(MakeBox(11.0f, 13.0f, -1.0f, 25.0f));
  nm.FlushPendingBuilds();
  REQUIRE(nm.Raycast(west, east, &hit));
  CHECK(hit.hit);
  CHECK(hit.hit_point.x > 9.5f);
  CHECK(hit.hit_point.x < 11.5f);
  CHECK(hit.t == doctest::Approx((hit.hit_point.x - west.x) / (east.x - west.x)));
  CHECK(std::abs(hit.hit_normal.x) > 0.9f);
  CHECK(nm.Raycast(west, east)); /* the hit is optional */

  /* A ray from outside the mesh is blocked where it starts. */
  REQUIRE(nm.Raycast({200.0f, 0.0f, 200.0f}, east, &hit));
  CHECK(hit.t == doctest::Approx(0.0f));
}

TEST_CASE("TiledNavMesh links can be switched off and on") {
  TiledNavMesh nm = MakeEmptyField();
  NavTileGeometry geom = MakeFlatFloor(0.0f, 0.0f, 8.0f, 24.0f, 0.0f);
  AddQuad(geom, {12.0f, 4.0f, 0.0f}, {12.0f, 4.0f, 24.0f}, {24.0f, 4.0f, 24.0f},
          {24.0f, 4.0f, 0.0f});
  nm.SetStaticGeometry(geom.vertices, geom.indices);
  const auto link = nm.AddOffMeshLink(
      NavOffMeshLink{.start = {7.0f, 0.0f, 12.0f}, .end = {13.0f, 4.0f, 12.0f}, .radius = 1.0f});
  nm.RebuildAllSync();

  const glm::vec3 below{3.0f, 0.0f, 12.0f};
  const glm::vec3 above{20.0f, 4.0f, 12.0f};
  std::vector<glm::vec3> path;
  CHECK(nm.FindPathEx(below, above, path) == NavPathStatus::Complete);

  REQUIRE(nm.SetOffMeshLinkEnabled(link, false));
  nm.FlushPendingBuilds();
  CHECK(nm.FindPathEx(below, above, path) == NavPathStatus::Partial);

  REQUIRE(nm.SetOffMeshLinkEnabled(link, true));
  nm.FlushPendingBuilds();
  CHECK(nm.FindPathEx(below, above, path) == NavPathStatus::Complete);
  CHECK_FALSE(nm.SetOffMeshLinkEnabled(link + 1000u, true));
}

TEST_CASE("TiledNavMesh edits affect only the paths that cross their tiles") {
  TiledNavMesh nm = MakeField();
  const std::vector<glm::vec3> path{{2.0f, 0.0f, 2.0f}, {22.0f, 0.0f, 2.0f}};
  const u64 before = nm.Version();
  CHECK_FALSE(nm.IsPathAffectedByEdits(path, 0u, before));

  (void)nm.AddObstacle(MakeBox(17.0f, 19.0f, 17.0f, 19.0f));
  nm.FlushPendingBuilds();
  const auto edited = nm.WorldToTile({18.0f, 0.0f, 18.0f});
  const auto untouched = nm.WorldToTile(path.front());
  CHECK(nm.TileVersion(edited.x, edited.y) > before);
  CHECK(nm.TileVersion(untouched.x, untouched.y) <= before);
  CHECK_FALSE(nm.IsPathAffectedByEdits(path, 0u, before));

  /* The tile in the middle of the path, which has no waypoint in it. */
  nm.MarkBoundsDirty(AABB{.min = {11.0f, -1.0f, 2.0f}, .max = {12.0f, 1.0f, 3.0f}});
  nm.FlushPendingBuilds();
  CHECK(nm.IsPathAffectedByEdits(path, 0u, before));
  CHECK_FALSE(nm.IsPathAffectedByEdits(path, 0u, nm.Version()));
  CHECK_FALSE(nm.IsPathAffectedByEdits(path, 2u, before)); /* past the end */
}

TEST_CASE("TiledNavMesh takes geometry from a provider and avoids expensive areas") {
  TiledNavMesh nm = MakeEmptyField();
  nm.SetGeometryProvider([](const AABB &, NavTileGeometry &out) {
    out = MakeFlatFloor(0.0f, 0.0f, 24.0f, 24.0f, 0.0f);
  });
  /* Water across the direct way, with dry ground north of z = 16. */
  (void)nm.AddObstacle(MakeBox(10.0f, 14.0f, -1.0f, 16.0f, NavArea::Water));
  nm.MarkAllTilesDirty();
  nm.FlushPendingBuilds();

  glm::vec3 nearest{0.0f};
  REQUIRE(nm.FindNearestPoint({4.0f, 1.0f, 8.0f}, {1.0f, 2.0f, 1.0f}, nearest));
  CHECK(nearest.y == doctest::Approx(0.0f).epsilon(0.3));

  std::vector<glm::vec3> verts;
  std::vector<u32> indices;
  nm.DebugTriangles(verts, indices);
  REQUIRE_FALSE(indices.empty());
  CHECK(indices.size() % 3u == 0u);
  for (const u32 index : indices)
    REQUIRE(index < verts.size());

  const auto northmost = [&nm](const NavQueryFilter &filter) {
    std::vector<glm::vec3> path;
    REQUIRE(nm.FindPathEx({4.0f, 0.0f, 8.0f}, {20.0f, 0.0f, 8.0f}, path, filter) ==
            NavPathStatus::Complete);
    f32 z = 0.0f;
    for (const glm::vec3 &point : path)
      z = std::max(z, point.z);
    return z;
  };
  NavQueryFilter filter;
  CHECK(northmost(filter) < 14.0f);
  filter.SetAreaCost(NavArea::Water, 50.0f);
  CHECK(filter.GetAreaCost(NavArea::Water) == doctest::Approx(50.0f));
  CHECK(northmost(filter) > 15.0f);
}

TEST_CASE("TiledNavMesh and its agents follow the origin of the world") {
  /* The same field, reached through coordinates that start 1000 m further on. */
  const glm::vec3 shift(1000.0f, 0.0f, -500.0f);
  const TiledNavMesh reference = MakeField();
  std::vector<glm::vec3> expected;
  REQUIRE(reference.FindPath({2.0f, 0.0f, 2.0f}, {21.0f, 0.0f, 20.0f}, expected));

  mosaic::ecs::World world;
  mosaic::ecs::ResourceContext resources;
  resources.Add<TiledNavMesh>(mosaic::kEngineModuleId, MakeField());
  TiledNavMesh &mesh = *resources.TryGet<TiledNavMesh>();
  const mosaic::ecs::Entity walker = world.Create();
  mosaic::ecs::AddTransform(world, walker).position = {2.0f, 0.0f, 2.0f};
  world.Add<mosaic::ai::NavMeshAgentComponent>(walker).SetTarget({21.0f, 0.0f, 20.0f});
  mosaic::ai::NavigationSystem navigation;
  mosaic::ecs::CommandBuffer commands;
  mosaic::ecs::SystemContext context{&world, commands, resources, 0.1f, 0.1f, 1.0f, 1u};
  for (int i = 0; i < 10; ++i)
    navigation.Execute(context);
  const u64 version = mesh.Version();

  mosaic::world::ShiftOrigin(world, shift);
  for (int i = 0; i < 100; ++i)
    navigation.Execute(context);
  const auto &agent = world.GetConst<mosaic::ai::NavMeshAgentComponent>(walker);
  const glm::vec3 arrived = world.GetConst<mosaic::ecs::TransformComponent>(walker).position;
  CHECK(agent.Done());
  CHECK(glm::length(arrived + shift - glm::vec3(21.0f, 0.0f, 20.0f)) < 0.5f);
  CHECK(mesh.Version() == version); /* nothing was rebuilt */

  /* Every way in and out of the mesh uses the new coordinates. */
  std::vector<glm::vec3> path;
  REQUIRE(mesh.FindPath(glm::vec3(2.0f, 0.0f, 2.0f) - shift, glm::vec3(21.0f, 0.0f, 20.0f) - shift,
                        path));
  REQUIRE(path.size() == expected.size());
  for (std::size_t i = 0u; i < path.size(); ++i)
    CHECK(glm::length(path[i] + shift - expected[i]) < 0.01f);
  glm::vec3 nearest{};
  REQUIRE(mesh.FindNearestPoint(glm::vec3(5.0f, 0.5f, 5.0f) - shift, glm::vec3(1.0f), nearest));
  CHECK(glm::length(nearest + shift - glm::vec3(5.0f, nearest.y, 5.0f)) < 0.01f);
  glm::vec3 slid{};
  REQUIRE(mesh.MoveAlongSurface(glm::vec3(5.0f, 0.0f, 5.0f) - shift,
                                glm::vec3(6.0f, 0.0f, 5.0f) - shift, slid));
  CHECK(slid.x + shift.x == doctest::Approx(6.0f).epsilon(0.001));
  NavRaycastHit hit{};
  CHECK_FALSE(
      mesh.Raycast(glm::vec3(5.0f, 0.0f, 5.0f) - shift, glm::vec3(9.0f, 0.0f, 5.0f) - shift, &hit));
  CHECK(mesh.WorldToTile(glm::vec3(23.0f, 0.0f, 1.0f) - shift) ==
        reference.WorldToTile({23.0f, 0.0f, 1.0f}));
  std::vector<glm::vec3> vertices;
  std::vector<u32> indices;
  mesh.DebugTriangles(vertices, indices);
  REQUIRE_FALSE(vertices.empty());
  CHECK(vertices.front().x < -900.0f);

  /* An obstacle placed now blocks the way where it was placed. */
  NavObstacle wall = MakeBox(11.0f, 13.0f, -1.0f, 25.0f);
  wall.box = {.min = wall.box.min - shift, .max = wall.box.max - shift};
  (void)mesh.AddObstacle(wall);
  mesh.FlushPendingBuilds();
  CHECK(mesh.FindPathEx(glm::vec3(2.0f, 0.0f, 2.0f) - shift, glm::vec3(21.0f, 0.0f, 20.0f) - shift,
                        path) != NavPathStatus::Complete);
}
