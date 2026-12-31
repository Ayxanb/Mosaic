#pragma once

#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <mosaic/assets/assets.hpp>
#include <mosaic/assets/pack_manifest.hpp>
#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>

#include "modules/editor_core/project_config.hpp"

namespace mosaic::editor {

/// A pack of the open project and where it is mounted from.
struct ProjectPack {
  PackManifest manifest{};
  std::string path{}; ///< UTF-8 path of the directory or .zip.
  bool is_zip = false;
  bool is_base = false; ///< The project itself, its Pack #0.

  /// `virtual_path` without the mount prefix, or nothing when it lies outside of the prefix.
  [[nodiscard]] std::optional<std::string_view>
  PathInside(std::string_view virtual_path) const noexcept;
};

/// Virtual paths of the content of one pack, in no order: no pack.json, no hidden files, and not
/// the packs in its mods/. Walks the disk, on any thread.
[[nodiscard]] Result<std::vector<std::string>> ListPackFiles(const ProjectPack &pack);

/// The open project: a directory with a pack.json, plus the packs in its mods/ directory. All of
/// them are mounted in one Assets, apart from the editor's own content. Main thread only; Content()
/// may be read from other threads while no project is being opened or closed.
class ProjectManager {
public:
  /// `engine_pack` is the UTF-8 path of the engine pack every project depends on.
  explicit ProjectManager(std::string engine_pack);
  ProjectManager(const ProjectManager &) = delete;
  ProjectManager &operator=(const ProjectManager &) = delete;

  /// Mounts the engine pack, the project and every directory or .zip in mods/ that has a pack.json,
  /// in dependency order. On an error, including one in a mod, the current project stays open.
  [[nodiscard]] VoidResult Open(std::string_view directory);
  /// Creates the directory with a pack.json of the given id and a scenes/ directory, then opens it.
  /// Fails with InvalidArgument when the directory already has a pack.json.
  [[nodiscard]] VoidResult Create(std::string_view directory, std::string_view pack_id);
  void Close() noexcept;
  /// Adds or replaces the hook of `owner`, called by Open and Close just before Content() is
  /// remounted, so that whoever reads it on other threads can stop. Not called when Open fails.
  void AddBeforeRemount(const void *owner, std::function<void()> hook);
  void RemoveBeforeRemount(const void *owner) noexcept;

  [[nodiscard]] bool IsOpen() const noexcept { return !root_.empty(); }
  /// UTF-8 path of the project directory; empty when none is open.
  [[nodiscard]] const std::string &Root() const noexcept { return root_; }
  /// In mount order, without the engine pack: a later pack overrides an earlier one.
  [[nodiscard]] std::span<const ProjectPack> Packs() const noexcept { return packs_; }
  [[nodiscard]] const Assets &Content() const noexcept { return assets_; }
  /// The same for the engine's services, which take it without const. Mounts nothing into it.
  [[nodiscard]] Assets &Content() noexcept { return assets_; }
  /// Sorted virtual paths of the content that the project and its mods have: nothing of the engine
  /// pack, no pack.json, no hidden files and not the packs in mods/ as files of the project. Walks
  /// the disk on every call.
  [[nodiscard]] Result<std::vector<std::string>> Files() const;
  /// UTF-8 path of the file to edit for a virtual path; empty when no pack has it on disk. That is
  /// the highest one, but the lowest of a JSON file, which the others only patch.
  [[nodiscard]] std::string DiskPath(std::string_view virtual_path) const;
  /// The same for a directory: that of the highest pack that has it on disk.
  [[nodiscard]] std::string DiskDirectory(std::string_view virtual_path) const;
  /// Changes whenever Content() is remounted.
  [[nodiscard]] u64 Generation() const noexcept { return generation_; }
  /// Per-project editor configuration loaded from .editor/project.json.
  [[nodiscard]] const ProjectConfig &Config() const noexcept { return config_; }
  /// Changes whenever Config() is loaded, saved, or reset.
  [[nodiscard]] u64 ConfigRevision() const noexcept { return config_revision_; }
  /// Why .editor/project.json could not be read; empty when it was, or when there is none. Config()
  /// then has the values from before, or the defaults for a project just opened.
  [[nodiscard]] const std::string &ConfigError() const noexcept { return config_error_; }
  /// Validates, saves .editor/project.json, and updates Config(). Never replaces a file that could
  /// not be read: it is read again instead, and the call fails either way.
  [[nodiscard]] VoidResult SaveConfig(ProjectConfig config);
  /// Reloads .editor/project.json from disk when a project is open.
  void ReloadConfig();

  /// Most recent first, without the ones that no longer exist. Stored in `file`, a JSON array.
  [[nodiscard]] static std::vector<std::string> LoadRecent(std::string_view file);
  [[nodiscard]] static VoidResult AddRecent(std::string_view file, std::string_view directory);

private:
  std::string engine_pack_{};
  std::string root_{};
  std::vector<ProjectPack> packs_{};
  Assets assets_{};
  ProjectConfig config_{};
  std::string config_error_{};
  u64 config_revision_ = 0u;
  u64 generation_ = 0u;
  std::vector<std::pair<const void *, std::function<void()>>> before_remount_hooks_{};
  void RunBeforeRemount();
};

} // namespace mosaic::editor
