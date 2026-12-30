#include <doctest.h>

#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/relations.hpp>
#include <mosaic/ecs/transforms.hpp>
#include <mosaic/ecs/world_hierarchy.hpp>
#include <mosaic/ecs/world_origin.hpp>
#include <mosaic/scene/scene_loader.hpp>
#include <mosaic/serialize/component_metadata.hpp>

using namespace mosaic;
using scene::SceneHandle;
using scene::SceneLoader;
using scene::SceneStatus;

namespace {

struct LoaderTarget {
  ecs::Entity entity = ecs::InvalidEntity;
  u32 value = 0u;
};
struct LoaderKnows {};

/* A room: "root" with two children, one of which refers to the other. */
constexpr std::string_view kRoom = R"({"schema_version": 1, "entities": [
  {"name": "root", "components": {"transform": {"position": [1, 0, 2]}}},
  {"parent": "root", "components": {"name": {"name": "lamp"},
                                    "transform": {"position": [0, 3, 0]}}},
  {"name": "switch", "parent": 0, "relations": {"test.loader.knows": ["lamp"]},
   "components": {"transform": {"position": [0, 1, 0]},
                  "test.loader.target": {"entity": "lamp", "value": 7}}}]})";

[[nodiscard]] serialize::TypeRegistry MakeRegistry() {
  serialize::TypeRegistry registry;
  REQUIRE(registry.Register<LoaderTarget>("test.loader.target", "Target", "Tests").has_value());
  REQUIRE(registry.RegisterRelation<LoaderKnows>("test.loader.knows").has_value());
  return registry;
}

[[nodiscard]] Result<JsonValue> ReadDocument(std::string_view path) {
  if (path == "missing")
    return std::unexpected(Error{ErrorCategory::FileNotFound, "no such scene"});
  if (path == "broken")
    return JsonValue::Parse(R"({"entities": [{"parent": "nobody"}]})");
  if (path == "large") {
    std::string text = R"({"entities": [)";
    for (int i = 0; i < 1000; ++i) {
      text += (i == 0 ? "" : ",");
      text += R"({"components": {"transform": {"position": [0, 0, )" + std::to_string(i) + "]}}}";
    }
    return JsonValue::Parse(text + "]}");
  }
  return JsonValue::Parse(kRoom);
}

[[nodiscard]] glm::vec3 WorldPosition(const ecs::World &world, ecs::Entity entity) {
  return glm::vec3(world.GetConst<ecs::WorldTransformComponent>(entity).world[3]);
}

} /* namespace */

MOSAIC_REFLECT_BEGIN(LoaderTarget)
MOSAIC_REFLECT_FIELD(entity)
MOSAIC_REFLECT_FIELD(value)
MOSAIC_REFLECT_END()

TEST_CASE("SceneLoader brings a scene in as InstantiateScene does, and takes it out again") {
  const serialize::TypeRegistry registry = MakeRegistry();
  ecs::World world;
  /* So that entity indices differ from those of the world the scene is prepared in. */
  std::vector<ecs::Entity> residents;
  for (int i = 0; i < 5; ++i)
    residents.push_back(world.Create());

  SceneLoader loader(world, registry, ReadDocument);
  const SceneHandle first = loader.Load("room");
  const SceneHandle second = loader.Load("room", {100.0, 0.0, 0.0});
  CHECK(loader.Status(first) == SceneStatus::Loading);
  CHECK(loader.Contents(first) == nullptr);
  CHECK(world.EntityCount() == residents.size());
  CHECK(loader.IsBusy());
  loader.Finish();
  CHECK_FALSE(loader.IsBusy());
  REQUIRE(loader.Status(first) == SceneStatus::Loaded);
  REQUIRE(loader.Status(second) == SceneStatus::Loaded);
  CHECK(world.EntityCount() == residents.size() + 6u);

  for (const auto &[handle, x] : {std::pair{first, 1.0f}, std::pair{second, 101.0f}}) {
    const std::vector<ecs::Entity> &entities = loader.Contents(handle)->entities;
    REQUIRE(entities.size() == 3u);
    const auto [root, lamp, control] = std::tuple{entities[0], entities[1], entities[2]};
    CHECK(world.GetConst<ecs::HierarchyComponent>(lamp).parent == root);
    CHECK(world.GetConst<ecs::HierarchyComponent>(control).parent == root);
    CHECK(world.GetConst<ecs::HierarchyComponent>(root).first_child == control);
    CHECK(world.GetConst<ecs::HierarchyComponent>(control).next_sibling == lamp);
    CHECK_FALSE(world.GetConst<ecs::HierarchyComponent>(lamp).next_sibling.IsValid());
    CHECK(world.HasRelation<ecs::ChildOf>(lamp, root));
    CHECK(world.HasRelation<LoaderKnows>(control, lamp));
    CHECK(world.GetConst<LoaderTarget>(control).entity == lamp);
    CHECK(world.GetConst<LoaderTarget>(control).value == 7u);
    /* In place at once, and later updates agree. */
    CHECK(WorldPosition(world, lamp) == glm::vec3(x, 3.0f, 2.0f));
    world::UpdateTransforms(world, 10u);
    CHECK(WorldPosition(world, lamp) == glm::vec3(x, 3.0f, 2.0f));
    CHECK(world.GetConst<ecs::WorldTransformComponent>(lamp).prev_world[3].x == x);
  }

  /* The game's own entity stays when the one it hangs on goes. */
  const ecs::Entity lamp = loader.Contents(first)->entities[1];
  REQUIRE(world::TrySetParent(world, residents[0], lamp));
  loader.Unload(first);
  CHECK(loader.Status(first) == SceneStatus::Unloading);
  CHECK(loader.Contents(first) == nullptr);
  loader.Finish();
  CHECK(loader.Status(first) == SceneStatus::Unloaded);
  CHECK(world.EntityCount() == residents.size() + 3u);
  REQUIRE(world.IsValid(residents[0]));
  CHECK_FALSE(world.GetConst<ecs::HierarchyComponent>(residents[0]).parent.IsValid());
  CHECK(loader.Status(second) == SceneStatus::Loaded);

  /* The slot is used again, and the old handle does not name the new scene. */
  const SceneHandle third = loader.Load("room");
  loader.Finish();
  CHECK(third != first);
  CHECK(loader.Status(first) == SceneStatus::Unloaded);
  CHECK(loader.Status(third) == SceneStatus::Loaded);
}

TEST_CASE("SceneLoader reports failures and abandons loads that are no longer wanted") {
  const serialize::TypeRegistry registry = MakeRegistry();
  ecs::World world;
  SceneLoader loader(world, registry, ReadDocument, 1u);
  const SceneHandle missing = loader.Load("missing");
  const SceneHandle broken = loader.Load("broken");
  const SceneHandle unwanted = loader.Load("large");
  loader.Unload(unwanted);
  CHECK(loader.Status(unwanted) == SceneStatus::Unloaded);
  loader.Finish();
  CHECK(world.EntityCount() == 0u);
  REQUIRE(loader.Status(missing) == SceneStatus::Failed);
  CHECK(loader.LoadError(missing)->category == ErrorCategory::FileNotFound);
  REQUIRE(loader.Status(broken) == SceneStatus::Failed);
  CHECK(loader.LoadError(broken)->message.find("nobody") != std::string::npos);
  loader.Unload(missing);
  CHECK(loader.Status(missing) == SceneStatus::Unloaded);
  CHECK(loader.LoadError(missing) == nullptr);

  /* A loader that goes away while it loads leaves nothing behind. */
  {
    SceneLoader short_lived(world, registry, ReadDocument, 1u);
    for (int i = 0; i < 4; ++i)
      (void)short_lived.Load("large");
  }
  CHECK(world.EntityCount() == 0u);
}

TEST_CASE("SceneLoader spreads unloading over updates and always gets somewhere") {
  const serialize::TypeRegistry registry = MakeRegistry();
  ecs::World world;
  SceneLoader loader(world, registry, ReadDocument);
  const SceneHandle large = loader.Load("large");
  loader.Finish();
  REQUIRE(world.EntityCount() == 1000u);
  loader.Unload(large);
  loader.Update(0.0f);
  CHECK(world.EntityCount() < 1000u);
  CHECK(world.EntityCount() > 0u);
  int updates = 1;
  for (; loader.IsBusy() && updates < 1000; ++updates)
    loader.Update(0.0f);
  CHECK(world.EntityCount() == 0u);
  CHECK(updates > 2);
}

TEST_CASE("SceneLoader places scenes in absolute coordinates wherever the origin is") {
  const serialize::TypeRegistry registry = MakeRegistry();
  ecs::World world;
  world.SetOrigin({50'000.0, 0.0, 0.0});
  SceneLoader loader(world, registry, ReadDocument);
  const SceneHandle room = loader.Load("room", {50'010.0, 0.0, 0.0});
  /* The origin moves while the scene is being prepared. */
  world::ShiftOrigin(world, {4.0f, 0.0f, 0.0f});
  loader.Finish();
  REQUIRE(loader.Status(room) == SceneStatus::Loaded);
  const ecs::Entity root = loader.Contents(room)->entities[0];
  CHECK(world.GetConst<ecs::TransformComponent>(root).position == glm::vec3(7.0f, 0.0f, 2.0f));
  CHECK(world::ToAbsolute(world, WorldPosition(world, root)) == glm::dvec3(50'011.0, 0.0, 2.0));
}

TEST_CASE("SceneLoader: component hooks see linked entities and may unload the scene") {
  const serialize::TypeRegistry registry = MakeRegistry();
  ecs::World world;
  for (int i = 0; i < 3; ++i)
    (void)world.Create();
  struct Context {
    SceneLoader *loader = nullptr;
    SceneHandle scene{};
    int calls = 0;
  } context;
  SceneLoader loader(world, registry, ReadDocument);
  context.loader = &loader;
  world.RegisterOnComponentAdded<LoaderTarget>(
      [](ecs::World &w, ecs::Entity entity, void *user) {
        auto &ctx = *static_cast<Context *>(user);
        ++ctx.calls;
        const ecs::Entity lamp = w.GetConst<LoaderTarget>(entity).entity;
        REQUIRE(w.IsValid(lamp));
        CHECK(w.GetConst<ecs::NameComponent>(lamp).Get() == "lamp");
        CHECK(ctx.loader->Status(ctx.scene) == SceneStatus::Loaded);
        ctx.loader->Unload(ctx.scene);
      },
      &context);
  context.scene = loader.Load("room");
  loader.Finish();
  CHECK(context.calls == 1);
  CHECK(loader.Status(context.scene) == SceneStatus::Unloaded);
  CHECK(world.EntityCount() == 3u);
}
