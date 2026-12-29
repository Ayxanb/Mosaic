#pragma once

#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/platform/process.hpp>

namespace mosaic {
class App;
} // namespace mosaic

namespace mosaic::editor {

class ProjectManager;

/// Global preference for the external code editor and optional Mosaic SDK fallback path.
struct CodeEditorConfig {
  std::string executable{};
  std::vector<std::string> file_args{};    ///< Empty selects preset args for `executable`.
  std::vector<std::string> project_args{}; ///< Empty selects preset args for `executable`.
  std::string mosaic_sdk_dir{};            ///< Optional SDK prefix for generated CMakePresets.json.

  bool operator==(const CodeEditorConfig &) const = default;
};

struct DetectedCodeEditor {
  std::string name{};
  std::string executable{};
};

/// Loads code editor settings from JSON; a missing file returns an empty config.
[[nodiscard]] Result<CodeEditorConfig> LoadCodeEditorConfig(std::string_view file);

/// Atomically writes code editor settings to JSON, creating parent directories.
[[nodiscard]] VoidResult SaveCodeEditorConfig(std::string_view file,
                                              const CodeEditorConfig &config);

/// Probes common install locations and PATH for known code editors.
[[nodiscard]] std::vector<DetectedCodeEditor> DetectInstalledCodeEditors();

/// Returns smart default CLI argument templates for opening a file (supports {project}, {file},
/// {line}).
[[nodiscard]] std::vector<std::string> DefaultFileArgsForEditor(std::string_view executable);

/// Returns smart default CLI argument templates for opening a project directory (supports
/// {project}).
[[nodiscard]] std::vector<std::string> DefaultProjectArgsForEditor(std::string_view executable);

/// Substitutes {project}, {file}, and {line} in `tmpl`. Arguments equal to "{project}" are omitted
/// when `project_root` is empty. Line 0 maps to 1.
[[nodiscard]] std::vector<std::string> ExpandEditorArgs(std::span<const std::string> tmpl,
                                                        std::string_view project_root,
                                                        std::string_view file_path, u32 line = 0u);

/// Splits a command-line argument string respecting double quotes.
[[nodiscard]] std::vector<std::string> SplitArgsLine(std::string_view text);

/// Formats an argument vector into a single editable line, quoting tokens with spaces.
[[nodiscard]] std::string JoinArgsLine(std::span<const std::string> args);

/// Manages the configured external code editor executable and launches files/projects detached.
class CodeEditorService {
public:
  using LauncherFn = std::function<VoidResult(const platform::ProcessDesc &)>;

  CodeEditorService() = default;

  /// Sets the JSON settings file and loads existing preferences if present.
  [[nodiscard]] VoidResult SetSettingsFile(std::string file);

  [[nodiscard]] const CodeEditorConfig &Config() const noexcept { return config_; }
  [[nodiscard]] bool IsConfigured() const noexcept { return !config_.executable.empty(); }

  /// Updates the active config and persists it when a settings file is set.
  [[nodiscard]] VoidResult SetConfig(CodeEditorConfig config);

  /// Overrides process launching (for tests). Passing null restores platform::LaunchDetached.
  void SetLauncher(LauncherFn launcher);

  /// Opens a project folder in the configured code editor.
  [[nodiscard]] VoidResult OpenProject(std::string_view project_root) const;

  /// Opens a file on disk (optionally at `line`) in the configured code editor.
  [[nodiscard]] VoidResult OpenFile(std::string_view project_root, std::string_view disk_path,
                                    u32 line = 0u) const;

  /// Resolves `virtual_path` on disk inside `project` and opens it in the configured code editor.
  [[nodiscard]] VoidResult OpenVirtualFile(const ProjectManager &project,
                                           std::string_view virtual_path, u32 line = 0u) const;

private:
  [[nodiscard]] VoidResult Launch(const platform::ProcessDesc &desc) const;

  std::string settings_file_{};
  CodeEditorConfig config_{};
  LauncherFn launcher_{};
};

/// Opens a file on disk in the code editor for the user. Says so in a notice when that fails, and
/// shows the settings when no code editor was chosen yet.
void OpenInCodeEditor(App &app, std::string_view disk_path, u32 line = 0u);
/// The settings part of it: returns whether a code editor was chosen.
[[nodiscard]] bool RequireCodeEditor(App &app);

} // namespace mosaic::editor
