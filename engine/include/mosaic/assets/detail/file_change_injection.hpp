#pragma once

#include <string>

#include <mosaic/assets/async_asset_loader.hpp>
#include <mosaic/base/export.hpp>

namespace mosaic::assets::detail {

/// Reports a changed file to an AsyncAssetLoader without a filesystem event, for tests of the
/// engine.
struct FileChangeInjection {
  MOSAIC_ASSETS_API static void Notify(AsyncAssetLoader &loader, std::string relative_path);
};

} // namespace mosaic::assets::detail
