#include <doctest.h>

#include <vector>

#include <glm/geometric.hpp>

#include <mosaic/ai/navigation.hpp>
#include <mosaic/ai/tiled_navmesh.hpp>
#include <mosaic/ecs/components_core.hpp>

using mosaic::ai::NavigationSystem;
using mosaic::ai::NavMeshAgentComponent;
using mosaic::ai::NavMeshBuildConfig;
using mosaic::ai::StepAlongPath;
using mosaic::ai::TiledNavMesh;
using mosaic::ai::TiledNavMeshConfig;

namespace {

struct Mesh {
  std::vector<glm::vec3> verts;
  std::vector<u32> idx;
};

/* Quad with corners given CCW from above, so the triangle normal faces +Y. */
void AddQuad(Mesh &m, glm::vec3 a, glm::vec3 b, glm::vec3 c, glm::vec3 d) {
  const u32 base = static_cast<u32>(m.verts.size());
  m.verts.push_back(a);
  m.verts.push_back(b);
  m.verts.push_back(c);
  m.verts.push_back(d);
  m.idx.insert(m.idx.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
}

/* Flat ground over [0,size] x [0,size] on XZ at y=0 in 1-unit cells; `keep`
   selects which cells exist so callers can carve walls. */
template <typename Keep> Mesh Ground(int size, Keep keep) {
  Mesh m;
  for (int x = 0; x < size; ++x)
    for (int z = 0; z < size; ++z) {
      if (!keep(x, z))
        continue;
      const float fx = static_cast<float>(x);
      const float fz = static_cast<float>(z);
      AddQuad(m, {fx, 0.0f, fz}, {fx, 0.0f, fz + 1}, {fx + 1, 0.0f, fz + 1}, {fx + 1, 0.0f, fz});
    }
  return m;
}

TiledNavMesh BakeGroundNavMesh(const Mesh &g, int size, NavMeshBuildConfig build = {}) {
  TiledNavMeshConfig cfg;
  cfg.world_bounds = mosaic::world::AABB{
      .min = {0.0f, -2.0f, 0.0f},
      .max = {static_cast<f32>(size), 6.0f, static_cast<f32>(size)},
  };
  cfg.tile_size = 32;
  cfg.build = build;

  auto created = TiledNavMesh::Create(cfg);
  REQUIRE(created.has_value());
  created->SetStaticGeometry(g.verts, g.idx);
  created->RebuildAllSync();
  return std::move(*created);
}

float PathLength(const std::vector<glm::vec3> &p) {
  float L = 0.0f;
  for (std::size_t i = 1; i < p.size(); ++i)
    L += glm::length(p[i] - p[i - 1]);
  return L;
}

} /* namespace */

TEST_CASE("Empty geometry produces zero active navmesh tiles and fails pathing "
          "cleanly") {
  TiledNavMesh nm = BakeGroundNavMesh(Mesh{}, 20);
  CHECK(nm.GetStats().active_tiles == 0u);

  std::vector<glm::vec3> path;
  CHECK_FALSE(nm.FindPath({2.0f, 0.0f, 2.0f}, {18.0f, 0.0f, 18.0f}, path));
}

TEST_CASE("Flat ground bakes and pathing crosses it") {
  const Mesh g = Ground(20, [](int, int) { return true; });
  TiledNavMesh nm = BakeGroundNavMesh(g, 20);
  REQUIRE(nm.IsValid());
  CHECK(nm.GetStats().active_tiles > 0u);

  std::vector<glm::vec3> path;
  REQUIRE(nm.FindPath({2.0f, 0.0f, 2.0f}, {18.0f, 0.0f, 18.0f}, path));
  CHECK(path.size() >= 2);
  CHECK(glm::length(path.front() - glm::vec3{2.0f, 0.0f, 2.0f}) < 1.5f);
  CHECK(glm::length(path.back() - glm::vec3{18.0f, 0.0f, 18.0f}) < 1.5f);
}

TEST_CASE("Pathing routes around a wall through its gap") {
  /* wall at x in {10,11} for z>=3, leaving a gap near z=0 */
  auto keep = [](int x, int z) { return !((x == 10 || x == 11) && z >= 3); };
  const Mesh g = Ground(20, keep);

  NavMeshBuildConfig cfg;
  cfg.walkable_radius = 0.3f; /* keep the gap open against erosion */
  TiledNavMesh nm = BakeGroundNavMesh(g, 20, cfg);
  REQUIRE(nm.IsValid());

  std::vector<glm::vec3> path;
  REQUIRE(nm.FindPath({5.0f, 0.0f, 10.0f}, {15.0f, 0.0f, 10.0f}, path));
  /* the direct line is ~10 units; a detour through the gap is much longer */
  CHECK(PathLength(path) > 14.0f);
}

TEST_CASE("StepAlongPath interpolates full 3D waypoints including elevation") {
  mosaic::ecs::TransformComponent tr;
  tr.position = {0.0f, 0.0f, 0.0f};
  tr.dirty = false;

  const std::vector<glm::vec3> waypoints = {{0.0f, 4.0f, 3.0f}, {10.0f, 4.0f, 3.0f}};
  u32 next = 0u;

  /* Distance to first waypoint is 5 units; 2.5 units moves halfway in X/Y/Z. */
  CHECK(StepAlongPath(tr, waypoints, next, 5.0f, 0.1f, 0.5f));
  CHECK(next == 0u);
  CHECK(tr.dirty);
  CHECK(tr.position.y == doctest::Approx(2.0f));
  CHECK(tr.position.z == doctest::Approx(1.5f));

  /* Snap onto first waypoint and advance index. */
  CHECK(StepAlongPath(tr, waypoints, next, 5.0f, 0.1f, 0.6f));
  CHECK(next == 1u);
  CHECK(tr.position.y == doctest::Approx(4.0f));
}

TEST_CASE("NavigationSystem retains pending repath when TiledNavMesh resource "
          "is absent") {
  namespace ecs = mosaic::ecs;

  ecs::World world;
  ecs::ResourceContext resources;
  const ecs::Entity e = world.Create();
  auto &tr = ecs::AddTransform(world, e);
  tr.position = {0.5f, 0.0f, 0.5f};
  auto &agent = world.Add<NavMeshAgentComponent>(e);
  agent.SetTarget({6.5f, 0.0f, 6.5f});

  NavigationSystem sys;
  ecs::CommandBuffer commands;
  ecs::SystemContext ctx{&world, commands, resources, 0.016f, 0.008f, 1.0f, 1u};

  /* Without a TiledNavMesh resource, repath stays pending cleanly. */
  sys.Execute(ctx);
  CHECK(agent.needs_repath);
  CHECK(agent.path.empty());

  /* Installing the resource repaths on the next tick; removing it
   * preserves the route. */
  NavMeshBuildConfig build;
  build.walkable_radius = 0.3f;
  const Mesh g = Ground(8, [](int, int) { return true; });
  resources.Add<TiledNavMesh>(mosaic::kEngineModuleId, BakeGroundNavMesh(g, 8, build));

  sys.Execute(ctx);
  CHECK_FALSE(agent.needs_repath);
  CHECK_FALSE(agent.path.empty());

  resources.Remove<TiledNavMesh>();
  agent.needs_repath = true;
  sys.Execute(ctx);
  CHECK(agent.needs_repath);
  CHECK_FALSE(agent.path.empty());
}

TEST_CASE("NavigationSystem repaths and steps agents in parallel using "
          "TiledNavMesh resource") {
  namespace ecs = mosaic::ecs;

  const Mesh g = Ground(16, [](int, int) { return true; });
  NavMeshBuildConfig build;
  build.walkable_radius = 0.3f;

  ecs::World world;
  ecs::ResourceContext resources;
  resources.Add<TiledNavMesh>(mosaic::kEngineModuleId, BakeGroundNavMesh(g, 16, build));

  std::vector<ecs::Entity> agents;
  for (u32 i = 0u; i < 64u; ++i) {
    const ecs::Entity e = world.Create();
    auto &tr = ecs::AddTransform(world, e);
    tr.position = {1.5f, 0.0f, 1.5f + static_cast<f32>(i % 12u)};
    auto &ag = world.Add<NavMeshAgentComponent>(e);
    ag.SetTarget({14.5f, 0.0f, 14.5f - static_cast<f32>(i % 12u)});
    agents.push_back(e);
  }

  NavigationSystem sys;
  ecs::CommandBuffer commands;
  ecs::SystemContext ctx{&world, commands, resources, 0.1f, 0.016f, 1.0f, 1u};
  sys.Execute(ctx);

  for (const ecs::Entity e : agents) {
    const auto &ag = world.GetConst<NavMeshAgentComponent>(e);
    CHECK_FALSE(ag.needs_repath);
    CHECK_FALSE(ag.path.empty());
  }
}
