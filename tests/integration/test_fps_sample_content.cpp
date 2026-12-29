#include <doctest.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <mosaic/ai/crowd_agent.hpp>
#include <mosaic/ai/navigation.hpp>
#include <mosaic/assets/assets.hpp>
#include <mosaic/assets/zip_pack.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/physics/components.hpp>
#include <mosaic/ecs/transforms.hpp>

#include "../../examples/fps_sample/src/fps_config.hpp"
#include "../../examples/fps_sample/src/fps_sentinels.hpp"

namespace {

using namespace mosaic;
namespace fs = std::filesystem;

/* The sample pack as the build lays it out: pack.json beside the contents of assets/. */
struct SamplePack {
  fs::path source = fs::path(MOSAIC_TEST_SOURCE_ROOT) / "examples" / "fps_sample";
  fs::path staged = fs::temp_directory_path() /
                    ("mosaic_fps_pack_" +
                     std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));

  SamplePack() {
    fs::create_directories(staged);
    fs::copy(source / "assets", staged, fs::copy_options::recursive);
    fs::copy_file(source / "pack.json", staged / "pack.json");
  }
  SamplePack(const SamplePack &) = delete;
  SamplePack &operator=(const SamplePack &) = delete;
  ~SamplePack() {
    std::error_code ec;
    fs::remove_all(staged, ec);
  }
};

ecs::Entity AddStaticBox(ecs::World &world, const glm::vec3 &pos, const glm::vec3 &size) {
  const ecs::Entity e = world.Create();
  auto &tr = ecs::AddTransform(world, e);
  tr.position = pos;
  tr.scale = size;
  tr.dirty = true;
  world.Add<ecs::ColliderComponent>(e);
  world.Add<ecs::RigidbodyComponent>(e).motion_type = ecs::MotionType::Static;
  return e;
}

} /* namespace */

TEST_CASE("The overdrive mod patches the arena config and replaces two assets") {
  const SamplePack base;
  const std::string base_dir = base.staged.string();
  const fs::path mod_source = base.source / "mods" / "overdrive_patch";
  std::string mod_dir = mod_source.string();
  SUBCASE("mounted as a folder") {}
  SUBCASE("mounted as a zip") {
    mod_dir = (base.staged.string() + "_mod.zip");
    ZipStreamWriter writer;
    REQUIRE(writer.Begin(mod_dir).has_value());
    for (const auto &entry : fs::recursive_directory_iterator(mod_source)) {
      if (entry.is_regular_file()) {
        const std::string name = fs::relative(entry.path(), mod_source).generic_string();
        REQUIRE(writer.AddFileFromDisk(name, entry.path().string(), false, true).has_value());
      }
    }
    REQUIRE(writer.Finish().has_value());
  }

  Assets plain;
  const std::array<std::string_view, 1> base_only = {base_dir};
  REQUIRE(plain.MountPackSet(base_only).has_value());
  Assets modded;
  const std::array<std::string_view, 2> with_mod = {mod_dir, base_dir};
  REQUIRE(modded.MountPackSet(with_mod).has_value());

  const auto before = fps_sample::LoadArenaConfig(plain);
  const auto after = fps_sample::LoadArenaConfig(modded);
  REQUIRE(before.has_value());
  REQUIRE(after.has_value());
  CHECK(after->title != before->title);
  CHECK(before->walk_speed == doctest::Approx(6.5f));
  CHECK(after->walk_speed == doctest::Approx(9.5f));
  CHECK(after->chase_speed == doctest::Approx(6.5f));
  CHECK(after->patrol_color == glm::vec3(1.0f, 0.2f, 0.9f)); /* from the $mixins file */
  /* $append adds a route behind the base ones. */
  REQUIRE(after->sentinel_routes.size() == before->sentinel_routes.size() + 1u);
  CHECK(
      std::ranges::equal(before->sentinel_routes,
                         std::span(after->sentinel_routes).first(before->sentinel_routes.size())));
  /* Fields the patch does not name keep the base value. */
  CHECK(after->sprint_speed == before->sprint_speed);
  CHECK(after->patrol_speed == before->patrol_speed);

  const auto base_look = fps_sample::LoadTargetLook(plain);
  const auto mod_look = fps_sample::LoadTargetLook(modded);
  REQUIRE(base_look.has_value());
  REQUIRE(mod_look.has_value());
  CHECK(mod_look->core_radius > base_look->core_radius);

  const auto base_shot = plain.ReadBytes("audio/shot.wav");
  const auto mod_shot = modded.ReadBytes("audio/shot.wav");
  REQUIRE(base_shot.has_value());
  REQUIRE(mod_shot.has_value());
  CHECK(*base_shot != *mod_shot);
  if (mod_dir.ends_with(".zip")) {
    modded.ClearMounts();
    std::error_code ec;
    fs::remove(mod_dir, ec);
  }
}

TEST_CASE("The arena navmesh routes around a wall") {
  ecs::World world;
  AddStaticBox(world, {0.0f, -0.25f, 0.0f}, {36.0f, 0.5f, 36.0f});
  AddStaticBox(world, {0.0f, 2.0f, 0.0f}, {12.0f, 4.0f, 1.0f});
  world::UpdateTransforms(world, 0u, true);

  const auto mesh = fps_sample::BuildArenaNavMesh(world);
  REQUIRE(mesh.has_value());
  std::vector<glm::vec3> path;
  REQUIRE(mesh->FindPath({0.0f, 0.2f, -5.0f}, {0.0f, 0.2f, 5.0f}, path));
  REQUIRE(path.size() > 2u);
  f32 widest = 0.0f;
  for (const glm::vec3 &point : path) {
    widest = std::max(widest, std::abs(point.x));
  }
  CHECK(widest > 6.0f);
}

TEST_CASE("The arena navmesh drops off the back of a deck and avoids the boost pad") {
  ecs::World world;
  AddStaticBox(world, {0.0f, -0.25f, 0.0f}, {36.0f, 0.5f, 36.0f});
  for (const f32 x : {-10.5f, 10.5f}) {
    AddStaticBox(world, {x, 0.9f, -4.5f}, {4.4f, 1.8f, 7.0f});
  }
  world::UpdateTransforms(world, 0u, true);

  const auto mesh = fps_sample::BuildArenaNavMesh(world);
  REQUIRE(mesh.has_value());
  for (const f32 x : {-10.5f, 10.5f}) {
    CAPTURE(x);
    const glm::vec3 floor{x, 0.0f, -14.0f};
    std::vector<ai::NavPathPoint> path;
    REQUIRE(mesh->FindDetailedPath({x, 1.8f, -3.0f}, floor, path));
    CHECK(glm::distance(path.back().position, floor) < 0.5f);
    CHECK(std::ranges::count(path, true, &ai::NavPathPoint::is_off_mesh) == 1);
    /* Only down: the decks have no stairs here, so there is no way up. */
    REQUIRE(mesh->FindDetailedPath(floor, {x, 1.8f, -3.0f}, path));
    CHECK(path.back().position.y < 1.0f);
  }
  std::vector<glm::vec3> around;
  REQUIRE(mesh->FindPath({0.0f, 0.0f, 3.0f}, {0.0f, 0.0f, 8.0f}, around));
  CHECK(around.size() > 2u);
}

TEST_CASE("The sentinel tree patrols, engages a detected target and flees when scattered") {
  ecs::World world;
  const ecs::Entity target = world.Create();
  const ecs::Entity e = world.Create();
  ecs::AddTransform(world, e).position = {0.0f, 1.0f, 0.0f};
  auto &bot = world.Add<fps_sample::SentinelBotComponent>(e);
  bot.waypoints = {{{8.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 8.0f}, {-8.0f, 0.0f, 0.0f}}};
  world.Add<ai::PerceptionComponent>(e);
  world.Add<ai::NavMeshAgentComponent>(e);

  const auto tree = fps_sample::MakeSentinelBehaviorTree({});
  ai::Blackboard blackboard;
  const auto tick = [&] {
    ai::BtContext ctx{.world = &world, .entity = e, .blackboard = &blackboard, .dt = 0.5f};
    CHECK(tree->Tick(ctx) == ai::BtStatus::Running);
  };
  const auto &agent = world.Get<ai::NavMeshAgentComponent>(e);

  tick();
  CHECK(agent.target == glm::vec3{8.0f, 0.0f, 0.0f});
  CHECK(agent.speed == doctest::Approx(2.6f));

  auto &perception = world.Get<ai::PerceptionComponent>(e);
  perception.detected_target = target;
  perception.last_known_target_pos = {0.0f, 0.0f, -10.0f};
  tick();
  CHECK(agent.target == perception.last_known_target_pos);
  CHECK(agent.speed == doctest::Approx(4.6f));

  auto &scattered = world.Get<fps_sample::SentinelBotComponent>(e);
  scattered.scatter_timer = 0.5f;
  scattered.scatter_dir = {1.0f, 0.0f, 0.0f};
  tick();
  CHECK(agent.target == glm::vec3{4.0f, 1.0f, 0.0f});
  CHECK(scattered.scatter_timer == 0.0f);
  tick();
  CHECK(agent.target == perception.last_known_target_pos);
}
