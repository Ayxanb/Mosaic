#pragma once

#include <filesystem>
#include <string_view>

namespace mosaic::editor {

class ProjectManager;

/// The hidden file of the project that keeps where the nodes of a graph are.
[[nodiscard]] std::filesystem::path PlacesFile(const ProjectManager &project,
                                               std::string_view virtual_path);
/// Whether the virtual path stays inside of the project.
[[nodiscard]] bool IsInsideProject(std::string_view virtual_path);

} // namespace mosaic::editor
