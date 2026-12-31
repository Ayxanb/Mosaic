#include "modules/editor_core/asset_list.hpp"

#include <utility>

#include <mosaic/app/app.hpp>

#include "modules/editor_core/project.hpp"

namespace mosaic::editor {

Result<std::shared_ptr<const std::vector<std::string>>> ProjectFiles(const App &app) {
  if (const auto *list = app.Query<AssetList>(); list != nullptr && list->paths) {
    return list->paths;
  }
  MOSAIC_TRY_ASSIGN(std::vector<std::string> files, app.Query<ProjectManager>()->Files());
  return std::make_shared<const std::vector<std::string>>(std::move(files));
}

} // namespace mosaic::editor
