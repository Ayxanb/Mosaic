#pragma once

#include <string>
#include <string_view>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>

#include "modules/editor_core/asset_rename.hpp"

namespace mosaic::serialize {
class TypeRegistry;
}

namespace mosaic::editor {

class ProjectManager;
struct AssetRename;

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

/// Renames or moves a file or directory inside Pack #0, and changes the references to it: fields of
/// components that name an asset, the prefab of an entity in `.scene.json` and `.prefab.json`, and
/// the textures of `.mat.json`. Other text that happens to read the same stays. When a file cannot
/// be written, everything is put back and the error names it. Mods and code are not looked at.
[[nodiscard]] Result<AssetRename> RenameAsset(const ProjectManager &project,
                                              const serialize::TypeRegistry &types,
                                              std::string_view old_virtual,
                                              std::string_view new_virtual);

/// Deletes a file or directory inside Pack #0. Refuses empty paths, root, and `pack.json`.
[[nodiscard]] VoidResult DeleteAsset(const ProjectManager &project, std::string_view virtual_path);

} // namespace mosaic::editor
