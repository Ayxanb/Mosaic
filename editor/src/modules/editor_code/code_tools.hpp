#pragma once

#include <array>
#include <string>
#include <string_view>
#include <vector>

#include <mosaic/base/defines.hpp>

#include "modules/editor_core/code_editor.hpp"
#include "modules/editor_core/code_project.hpp"

namespace mosaic {
class App;
} // namespace mosaic

namespace mosaic::editor {

/// Owns the Project & Code Settings glass window plus the New Module and New C++ File modals.
/// Main thread only.
class CodeTools {
public:
  explicit CodeTools(App &app) noexcept : app_(app) {}

  void OpenSettings(int tab = 0);
  void CloseSettings() noexcept { settings_open_ = false; }
  [[nodiscard]] bool IsSettingsOpen() const noexcept { return settings_open_; }
  [[nodiscard]] int ActiveTab() const noexcept { return active_tab_; }

  void OpenNewModule();
  void OpenNewCppFile(std::string_view target_dir);
  void OpenProjectInEditor();
  void InitializeProject();

  void Draw();

private:
  void SyncProjectDraft();
  void SyncEditorDraft();
  void RefreshDetectedEditors();
  [[nodiscard]] std::string ResolveSdkPrefix() const;
  [[nodiscard]] CodeProjectOptions MakeCodeOptions() const;
  void PostError(const char *title, const std::string &message) const;
  void PostInfo(const char *title, const std::string &message) const;
  void PostSuccess(const char *title, const std::string &message) const;
  void RefreshAssets() const;

  void DrawSettingsWindow();
  void DrawAssetDirsTab();
  void DrawCodeEditorTab();
  void DrawModulesTab();
  void DrawNewModuleModal();
  void DrawNewCppFileModal();
  void DrawRemoveModuleModal();

  App &app_;
  bool settings_open_ = false;
  int active_tab_ = 0; // 0=Asset Directories, 1=Code & Editor, 2=Modules
  int requested_tab_ = -1;

  u64 synced_project_gen_ = ~0ull;
  u64 synced_config_rev_ = ~0ull;
  std::array<char, 128> dir_scenes_{};
  std::array<char, 128> dir_animations_{};
  std::array<char, 128> dir_materials_{};
  std::array<char, 128> dir_prefabs_{};
  std::array<char, 128> dir_shaders_{};
  std::array<char, 128> dir_meshes_{};
  std::array<char, 128> dir_textures_{};
  std::array<char, 128> dir_sounds_{};
  std::array<char, 128> dir_other_{};
  std::array<char, 128> source_dir_{};
  std::string dir_error_{};
  std::string source_error_{};

  bool editor_synced_ = false;
  bool detected_loaded_ = false;
  std::vector<DetectedCodeEditor> detected_editors_{};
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
  std::vector<u8> mod_dep_selected_{};
  bool mod_include_component_ = true;
  bool mod_include_system_ = true;
  bool mod_open_in_editor_ = true;
  std::string mod_error_{};

  // New C++ File modal state.
  bool open_new_cpp_ = false;
  int cpp_template_ = 0; // maps to CppFileTemplate
  int cpp_dest_index_ = 0;
  std::string cpp_custom_dir_{};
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
