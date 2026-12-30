#pragma once

#include <string>
#include <string_view>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>

#include "modules/editor_core/asset_drag.hpp"

namespace mosaic::editor {

class ProjectManager;

/// Per-type subdirectories stored strictly inside the project's assets/ root.
struct AssetDirectories {
  std::string scenes = "scenes";
  std::string animations = "animations";
  std::string materials = "materials";
  std::string prefabs = "prefabs";
  std::string shaders = "shaders";
  std::string meshes = "meshes";
  std::string textures = "textures";
  std::string sounds = "audio";
  std::string other = "data";

  bool operator==(const AssetDirectories &) const = default;
};

/// One modular C++ feature registered in .editor/project.json.
struct ProjectModuleEntry {
  std::string name{}; ///< Lowercase snake_case directory name under <source_dir>/modules/.
  std::string id{};   ///< Mosaic ModuleDesc::id (e.g. "game.combat").
  std::string version = "0.1.0";
  i32 load_order = 0;
  std::vector<std::string> deps{}; ///< Required module ids.
  bool enabled = true;

  bool operator==(const ProjectModuleEntry &) const = default;
};

/// Editor configuration for a project, stored in <project>/.editor/project.json.
struct ProjectConfig {
  static constexpr std::string_view kAssetsRoot = "assets";
  static constexpr std::string_view kConfigPath = ".editor/project.json";

  AssetDirectories asset_dirs{};
  std::string source_dir = "src";
  /// Virtual path of the scene that the project begins with outside of the editor; empty for none.
  std::string startup_scene{};
  std::vector<ProjectModuleEntry> modules{};

  /// Relative subdirectory inside assets/ for asset kinds, or source_dir for AssetKind::Code.
  [[nodiscard]] std::string &SubdirFor(AssetKind kind) noexcept;
  [[nodiscard]] std::string_view SubdirFor(AssetKind kind) const noexcept;

  /// Virtual directory inside the project (e.g. "assets/scenes", or "src" for AssetKind::Code).
  [[nodiscard]] std::string AssetDirectory(AssetKind kind) const;

  /// Virtual directory holding project C++ modules ("<source_dir>/modules").
  [[nodiscard]] std::string ModulesDirectory() const;

  /// Resolves a bare file name or explicit virtual path. Bare names go into AssetDirectory(kind).
  /// Appends `required_suffix` if not already present (case-insensitive).
  [[nodiscard]] std::string ResolveAssetPath(AssetKind kind, std::string_view name_or_path,
                                             std::string_view required_suffix = {}) const;

  /// Finds the first unused virtual path <dir>/<base_stem>[_N]<suffix> inside the project.
  [[nodiscard]] std::string NextAvailableAssetPath(const ProjectManager &project, AssetKind kind,
                                                   std::string_view base_stem,
                                                   std::string_view suffix) const;

  bool operator==(const ProjectConfig &) const = default;
};

/// Normalizes a user-supplied asset subdirectory so it stays strictly inside assets/.
/// Accepts "scenes", "assets/scenes", or "" (meaning assets/ itself). Rejects absolute paths,
/// drive letters, `..`, `.`, empty segments, and hidden segments.
[[nodiscard]] Result<std::string> NormalizeAssetSubdir(std::string_view input);

/// Normalizes the project's C++ source directory (e.g. "src", "source", "code/src").
/// Rejects empty, absolute paths, drive letters, `..`, `.`, hidden segments, and reserved
/// top-level directories ("assets", "mods", "build").
[[nodiscard]] Result<std::string> NormalizeSourceDir(std::string_view input);

/// Normalizes and validates every field in `config`.
[[nodiscard]] VoidResult ValidateProjectConfig(ProjectConfig &config);

/// Validates the enabled module graph using mosaic::ResolveModuleGraph (ids, versions, missing
/// dependencies, and cycles).
[[nodiscard]] VoidResult ValidateProjectModules(const ProjectConfig &config);

/// Loads <project_root>/.editor/project.json. A missing file returns default ProjectConfig{}.
[[nodiscard]] Result<ProjectConfig> LoadProjectConfig(std::string_view project_root);

/// Validates and atomically writes <project_root>/.editor/project.json.
[[nodiscard]] VoidResult SaveProjectConfig(std::string_view project_root,
                                           const ProjectConfig &config);

/// Creates every configured asset directory inside assets/ as well as <source_dir>/.
[[nodiscard]] VoidResult EnsureAssetDirectories(const ProjectManager &project);

} // namespace mosaic::editor
