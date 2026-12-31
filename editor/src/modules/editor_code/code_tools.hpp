#pragma once

#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <mosaic/base/defines.hpp>

#include "modules/editor_core/code_editor.hpp"
#include "modules/editor_core/code_project.hpp"
#include "modules/editor_core/project_config.hpp"

namespace mosaic {
class App;
} // namespace mosaic

namespace mosaic::editor {

/// Owns the Project & Code Settings glass window plus the New Module and New C++ File modals.
/// Main thread only.
class CodeTools {
public:
  explicit CodeTools(App &app) noexcept : app_(app) {}

  enum class SettingsTab : u8 { AssetDirectories, CodeEditor, Modules };
  static constexpr size_t kAssetDirectories = 9u;

  void OpenSettings(SettingsTab tab);
  [[nodiscard]] bool IsSettingsOpen() const noexcept { return settings_open_; }
  [[nodiscard]] SettingsTab ActiveTab() const noexcept { return active_tab_; }

  void OpenNewModule();
  void OpenNewCppFile(std::string_view target_dir);
  void OpenProjectInEditor();
  void InitializeProject();

  void Draw();

private:
  void SyncProjectDraft();
  void SyncEditorDraft();
  void SetDirectoryDrafts(const AssetDirectories &directories);
  [[nodiscard]] CodeEditorConfig EditorDraft() const;
  [[nodiscard]] std::string ResolveSdkPrefix() const;
  [[nodiscard]] CodeProjectOptions MakeCodeOptions() const;
  void PostError(const char *title, const std::string &message) const;
  void PostSuccess(const char *title, const std::string &message) const;
  void RefreshAssets() const;
  void OpenCreated(const CreatedFilesResult &created);
  void DrawSettingsWindow();
  void DrawAssetDirsTab();
  void DrawCodeEditorTab();
  void DrawModulesTab();
  void DrawNewModuleModal();
  void DrawNewCppFileModal();
  void DrawRemoveModuleModal();

  App &app_;
  bool settings_open_ = false;
  SettingsTab active_tab_ = SettingsTab::AssetDirectories;
  std::optional<SettingsTab> requested_tab_{};
  u64 synced_project_gen_ = ~0ull;
  u64 synced_config_rev_ = ~0ull;
  std::array<std::array<char, 128>, kAssetDirectories> directories_{};
  std::array<char, 128> source_dir_{};
  std::string dir_error_{};
  std::string source_error_{};

  bool editor_synced_ = false;
  std::optional<std::vector<DetectedCodeEditor>> detected_editors_{}; // looked for once
  std::array<char, 512> editor_exe_{};
  std::array<char, 256> editor_file_args_{};
  std::array<char, 256> editor_project_args_{};
  std::array<char, 512> mosaic_sdk_dir_{};

  // New Module modal state.
  bool open_new_module_ = false;
  std::array<char, 64> mod_name_{};
  std::array<char, 128> mod_id_{};
  bool mod_id_edited_ = false;
  std::array<char, 32> mod_version_{};
  int mod_load_order_ = 0;
  std::vector<std::string> mod_deps_{}; // module ids
  bool mod_include_component_ = true;
  bool mod_include_system_ = true;
  bool mod_open_in_editor_ = true;
  std::string mod_error_{};

  // New C++ File modal state.
  bool open_new_cpp_ = false;
  size_t cpp_template_ = 0u; // a CppFileTemplate
  std::string cpp_directory_{};
  std::array<char, 96> cpp_stem_{};
  std::array<char, 96> cpp_namespace_{};
  bool cpp_open_in_editor_ = true;
  std::string cpp_error_{};

  // Remove Module modal state.
  bool open_remove_module_ = false;
  std::string remove_module_name_{};
  std::string remove_module_id_{};
};

} // namespace mosaic::editor
