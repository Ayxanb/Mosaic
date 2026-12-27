/* Runs before main, which belongs to the headless example: exits with 5 unless the installed asset
   loader dispatches by priority, honours a cancellation and delivers into an AssetCache. No job
   system is running yet, so the loads run inline. */

#include <cstdlib>
#include <string>
#include <string_view>

#include <mosaic/assets/asset_cache.hpp>
#include <mosaic/assets/async_asset_loader.hpp>

namespace {

struct TextTag {};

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
  if (!cancelled || !delivered || load_order != "cb" || !text || *text != "b")
    std::exit(5);
  return true;
}();

} /* namespace */
