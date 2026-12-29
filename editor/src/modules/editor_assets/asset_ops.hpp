#pragma once

#include <string>
#include <string_view>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>

namespace mosaic::editor {

class ProjectManager;

struct RenameResult {
  u32 updated_files = 0u; ///< Number of JSON asset files whose references were rewritten.
  u32 failed_files = 0u;  ///< Files that still have the old path, because writing them failed.
};

/// Resolves a virtual path inside Pack #0 (the project directory itself). Rejects closed projects,
/// zip-backed Pack #0, absolute paths, backslashes, `..` traversal, and `pack.json`.
[[nodiscard]] Result<std::string> ResolvePack0Path(const ProjectManager &project,
                                                   std::string_view virtual_path);

[[nodiscard]] VoidResult CreateAssetFolder(const ProjectManager &project,
                                           std::string_view virtual_dir);
[[nodiscard]] VoidResult CreateSceneFile(const ProjectManager &project,
                                         std::string_view virtual_path);
[[nodiscard]] VoidResult CreateMaterialFile(const ProjectManager &project,
                                            std::string_view virtual_path);
[[nodiscard]] VoidResult CreateAnimGraphFile(const ProjectManager &project,
                                             std::string_view virtual_path);
[[nodiscard]] VoidResult CreatePrefabFile(const ProjectManager &project,
                                          std::string_view virtual_path);
[[nodiscard]] VoidResult CreateShaderFile(const ProjectManager &project,
                                          std::string_view virtual_path);

/// Renames or moves a file or directory inside Pack #0 and rewrites matching virtual-path strings
/// across `.scene.json`, `.prefab.json`, `.mat.json`, and `.animgraph` files in Pack #0.
[[nodiscard]] Result<RenameResult> RenameAsset(const ProjectManager &project,
                                               std::string_view old_virtual,
                                               std::string_view new_virtual);

/// Deletes a file or directory inside Pack #0. Refuses empty paths, root, and `pack.json`.
[[nodiscard]] VoidResult DeleteAsset(const ProjectManager &project, std::string_view virtual_path);

} // namespace mosaic::editor
