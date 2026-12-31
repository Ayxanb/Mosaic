#include "node_graph/document_files.hpp"

#include <algorithm>
#include <format>
#include <string>

#include <mosaic/base/path_arg.hpp>
#include <mosaic/platform/filesystem.hpp>

#include "modules/editor_core/project.hpp"
#include "modules/editor_core/util.hpp"
namespace mosaic::editor {

namespace fs = std::filesystem;

namespace {

[[nodiscard]] bool IsInsideProject(std::string_view virtual_path) {
  const fs::path path = PathFromUtf8<fs::path>(virtual_path);
  return !path.empty() && !path.has_root_path() &&
         std::ranges::none_of(path,
                              [](const fs::path &part) { return part == ".." || part == "."; });
}

} // namespace
fs::path PlacesFile(const ProjectManager &project, std::string_view virtual_path) {
  return PathFromUtf8<fs::path>(project.Root()) / ".editor" / "graphs" /
         PathFromUtf8<fs::path>(std::string(virtual_path) + ".json");
}

Result<fs::path> NewDocumentFile(const ProjectManager &project, std::string_view virtual_path,
                                 std::string_view extension) {
  if (!project.IsOpen()) {
    return std::unexpected(Invalid("no project is open"));
  }
  if (!virtual_path.ends_with(extension) || virtual_path.size() == extension.size() ||
      !IsInsideProject(virtual_path)) {
    return std::unexpected(
        Invalid(std::format("the path must be inside of the project and end in {}", extension)));
  }
  const ProjectPack &base = project.Packs().front();
  const auto inside = base.PathInside(virtual_path);
  if (!inside) {
    return std::unexpected(
        Invalid("the path must start with '" + base.manifest.mount_prefix + "/'"));
  }
  fs::path file = PathFromUtf8<fs::path>(base.path) / PathFromUtf8<fs::path>(*inside);
  if (platform::fs::Exists(file)) {
    return std::unexpected(Invalid("there is already such a file"));
  }
  return file;
}

} // namespace mosaic::editor
