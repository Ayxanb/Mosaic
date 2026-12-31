#pragma once

#include <filesystem>
#include <string_view>

#include <mosaic/base/error.hpp>
namespace mosaic::editor {

class ProjectManager;

/// The hidden file of the project that keeps where the nodes of a graph are.
[[nodiscard]] std::filesystem::path PlacesFile(const ProjectManager &project,
                                               std::string_view virtual_path);
/// Where a new document of the project goes on disk. Fails when `virtual_path` leads out of the
/// project, does not end in `extension`, or has a file already.
[[nodiscard]] Result<std::filesystem::path> NewDocumentFile(const ProjectManager &project,
                                                            std::string_view virtual_path,
                                                            std::string_view extension);
} // namespace mosaic::editor
