#include "node_graph/document_files.hpp"

#include <string>

#include <mosaic/base/path_arg.hpp>

#include "modules/editor_core/project.hpp"

namespace mosaic::editor {

namespace fs = std::filesystem;

fs::path PlacesFile(const ProjectManager &project, std::string_view virtual_path) {
  return PathFromUtf8<fs::path>(project.Root()) / ".editor" / "graphs" /
         PathFromUtf8<fs::path>(std::string(virtual_path) + ".json");
}

bool IsInsideProject(std::string_view virtual_path) {
  const fs::path path = PathFromUtf8<fs::path>(virtual_path);
  if (path.empty() || path.has_root_path()) {
    return false;
  }
  for (const fs::path &part : path) {
    if (part == ".." || part == ".") {
      return false;
    }
  }
  return true;
}

} // namespace mosaic::editor
