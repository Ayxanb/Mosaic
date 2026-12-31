#pragma once

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>

#include "modules/editor_core/asset_rename.hpp"

namespace mosaic {
class App;
} // namespace mosaic

namespace mosaic::editor {

inline constexpr std::string_view kSceneExtension = ".scene.json";

/// What the user does with scene files and projects, for every panel that offers it. An action that
/// replaces the scene asks about unsaved changes first and posts a notice when it fails, since it
/// may run long after the call. Main thread only.
class FileActions {
public:
  /// `app` holds the services of editor.core, and FileDialogs for the calls that need them.
  explicit FileActions(App &app) noexcept : app_(app) {}

  /// Keeps the recent projects in this file, the open one included; empty keeps none.
  void SetRecentFile(std::string file);
  /// UTF-8 directories, the latest first.
  [[nodiscard]] std::span<const std::string> RecentProjects() const noexcept { return recent_; }

  void NewScene();
  /// Opens a scene file, given as a UTF-8 path.
  void OpenScene(std::string file);
  /// Opens a scene of the project by its virtual path.
  void OpenSceneAsset(std::string_view path);
  /// Opens a scene, material or animation graph of the project where it is edited. False when
  /// nothing edits that kind of file.
  [[nodiscard]] bool OpenAsset(const std::string &path);
  /// Opens the project in a directory and closes the scene of the previous one.
  void OpenProject(std::string directory);
  /// Makes a project in a directory, named after it, and opens it.
  void CreateProject(std::string directory);
  void CloseProject();
  /// Posts a notice when the settings of the open project cannot be read, and takes it back
  /// otherwise.
  void ReportConfig();

  /// Saves the scene, asking for a file when it has none. False when the user chose none.
  [[nodiscard]] Result<bool> SaveScene();
  [[nodiscard]] Result<bool> SaveSceneAs();
  /// Follows a renamed scene file. A scene that was rewritten, or whose changes were discarded, is
  /// opened again, which ends its undo history.
  void SceneRenamed(const AssetRename &rename);
  /// Ask for a file or directory and open it.
  [[nodiscard]] VoidResult ChooseScene();
  [[nodiscard]] VoidResult ChooseProject();
  [[nodiscard]] VoidResult ChooseNewProject();

private:
  void Report(std::string title, const VoidResult &result);
  // After saving: names the components that the file does not have.
  void ReportLeftOut();
  [[nodiscard]] std::string SceneDirectory() const;
  [[nodiscard]] Result<std::string> PickProjectDirectory() const;
  /// Puts the open project first among the recent ones.
  void Remember();

  App &app_;
  std::string recent_file_{};
  std::vector<std::string> recent_{};
};

} // namespace mosaic::editor
