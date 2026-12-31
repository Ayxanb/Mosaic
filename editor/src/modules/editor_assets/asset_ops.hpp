#pragma once

#include <string>
#include <string_view>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>

#include "modules/editor_core/asset_rename.hpp"

namespace mosaic::serialize {
class TypeRegistry;
}

namespace mosaic::editor {

class ProjectManager;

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
/// be written, everything is put back and the error names it. Mods and shader includes are not
/// changed: the warnings name those that still use the old path.
[[nodiscard]] Result<AssetRename> RenameAsset(const ProjectManager &project,
                                              const serialize::TypeRegistry &types,
                                              std::string_view old_virtual,
                                              std::string_view new_virtual);

/// The files of the project and its mods that would miss `virtual_path`, or what is inside of it:
/// scenes, prefabs and materials that name it, shaders that include it, and files of mods that
/// replace it. Its own files are not listed. Sorted.
[[nodiscard]] Result<std::vector<std::string>> FindAssetUsers(const ProjectManager &project,
                                                              const serialize::TypeRegistry &types,
                                                              std::string_view virtual_path);

/// Moves a file or directory of Pack #0 into .editor/trash, and returns where it is now, relative
/// to the project. Refuses empty paths, root, and `pack.json`.
[[nodiscard]] Result<std::string> DeleteAsset(const ProjectManager &project,
                                              std::string_view virtual_path);

} // namespace mosaic::editor
