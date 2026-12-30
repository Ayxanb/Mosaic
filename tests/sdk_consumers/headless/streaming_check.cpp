/* Runs before main, which belongs to the headless example: exits with 5 unless the installed asset
   loader dispatches by priority, honours a cancellation and delivers into an AssetCache, and
   scenes load into a world and out of it again. No job system is running yet, so the loads run
   inline. */

#include <cstdlib>
#include <string>
#include <string_view>

#include <mosaic/assets/asset_cache.hpp>
#include <mosaic/assets/async_asset_loader.hpp>
#include <mosaic/scene/scene_loader.hpp>

namespace {

struct TextTag {};

bool ScenesLoadAndUnload() {
  using namespace mosaic;
  const serialize::TypeRegistry types;
  ecs::World world;
  scene::SceneLoader loader(world, types, [](std::string_view name) {
    return JsonValue::Parse(R"({"entities": [{"components": {"name": {"name": ")" +
                            std::string(name) + R"("}, "transform": {"position": [1, 2, 3]}}}]})");
  });
  const scene::SceneHandle first = loader.Load("first");
  const scene::SceneHandle second = loader.Load("second", {1000.0, 0.0, 0.0});
  loader.Finish();
  const scene::SceneLoadResult *contents = loader.Contents(second);
  if (contents == nullptr || contents->entities.size() != 1u || world.EntityCount() != 2u ||
      world.Get<ecs::TransformComponent>(contents->entities[0]).position.x != 1001.0f)
    return false;
  loader.Unload(first);
  loader.Unload(second);
  loader.Finish();
  return world.EntityCount() == 0u;
}

[[maybe_unused]] const bool kStreamingChecked = [] {
  using namespace mosaic::assets;
  using Cache = AssetCache<TextTag, std::string>;
  AsyncAssetLoader loader;
  Cache cache;
  Cache::Handle last{};
  std::string load_order;

  const auto request = [&](const char *path, LoadPriority priority) {
    return loader.RequestTyped<std::string>(
        path,
        [&load_order](std::string_view name) -> mosaic::Result<std::string> {
          load_order += name;
          return std::string(name);
        },
        [&](std::string_view name, mosaic::Result<std::string> loaded) {
          const auto handle =
              cache.GetOrLoad(name, [&loaded](std::string_view) { return std::move(loaded); });
          if (handle)
            last = *handle;
        },
        priority);
  };
  (void)request("b", LoadPriority::Background);
  const AsyncRequestId dropped = request("x", LoadPriority::Normal);
  (void)request("c", LoadPriority::Critical);
  const bool cancelled = loader.Cancel(dropped);
  loader.Initialize();

  const bool delivered = loader.PollCompletions() == 2u;
  const auto text = cache.Get(last);
  if (!cancelled || !delivered || load_order != "cb" || !text || *text != "b" ||
      !ScenesLoadAndUnload())
    std::exit(5);
  return true;
}();

} /* namespace */
