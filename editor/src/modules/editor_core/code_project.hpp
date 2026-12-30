#pragma once

#include <string>
#include <string_view>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>

namespace mosaic::editor {

class ProjectManager;

struct CodeProjectStatus {
  bool has_cmake = false;
  bool has_presets = false;
  bool has_game_json = false;
  bool has_game_entry = false;
  bool has_modules_header = false;

  [[nodiscard]] bool IsInitialized() const noexcept {
    return has_cmake && has_game_json && has_game_entry;
  }
};

struct CodeProjectOptions {
  std::string sdk_prefix{}; ///< Optional fallback Mosaic SDK path appended to CMAKE_PREFIX_PATH.
  bool write_gitignore = true;
};

struct CreatedFilesResult {
  std::vector<std::string> virtual_paths{};
  std::vector<std::string> disk_paths{};
};

struct CreateModuleRequest {
  std::string name{}; ///< Lowercase snake_case name, e.g. "combat".
  std::string id{};   ///< Mosaic module id; defaults to "game.<name>" when empty.
  std::string version = "0.1.0";
  i32 load_order = 0;
  std::vector<std::string> deps{}; ///< Required module ids.
  bool include_component = true;
  bool include_system = true;
  bool initialize_code_project = true;
  CodeProjectOptions code_options{};
};

enum class CppFileTemplate : u8 {
  SourceAndHeader,
  HeaderOnly,
  SourceOnly,
  ComponentHeader,
  SystemPair
};

struct CreateCppFileRequest {
  std::string stem{};           ///< File base name without extension, e.g. "PlayerHealth".
  std::string directory{};      ///< Virtual directory; empty uses project.Config().source_dir.
  std::string namespace_name{}; ///< Optional C++ namespace (e.g. "game::combat").
  CppFileTemplate tmpl = CppFileTemplate::SourceAndHeader;
  bool initialize_code_project = false;
  CodeProjectOptions code_options{};
};

/// Validates a lowercase snake_case module name and rejects reserved C++ keywords.
[[nodiscard]] VoidResult ValidateModuleName(std::string_view name);

/// Validates a dot-separated lowercase module id (e.g. "game.combat").
[[nodiscard]] VoidResult ValidateModuleId(std::string_view id);

/// Validates a C++ file base name ([A-Za-z_][A-Za-z0-9_]*).
[[nodiscard]] VoidResult ValidateCppStem(std::string_view stem);

/// Converts "my_combat_mod" to "MyCombatMod".
[[nodiscard]] std::string ToPascalCase(std::string_view snake);

/// Checks which C++ project files already exist in `project`.
[[nodiscard]] CodeProjectStatus InspectCodeProject(const ProjectManager &project);

/// Creates any missing C++ game-library scaffold files (CMakeLists.txt, CMakePresets.json,
/// game.json, .gitignore, <source_dir>/game_modules.hpp, <source_dir>/game.cpp and
/// standalone/main.cpp, the program that runs the project without the editor). Never overwrites
/// existing user files.
[[nodiscard]] VoidResult InitializeCodeProject(ProjectManager &project,
                                               const CodeProjectOptions &opts = {});

/// Regenerates <source_dir>/game_modules.hpp from the enabled modules and the startup scene in
/// project.Config().
[[nodiscard]] VoidResult SyncGameModulesHeader(const ProjectManager &project);

/// Scaffolds a new Mosaic module under <source_dir>/modules/<name>/, registers it in
/// .editor/project.json, and regenerates game_modules.hpp.
[[nodiscard]] Result<CreatedFilesResult> CreateProjectModule(ProjectManager &project,
                                                             const CreateModuleRequest &req);

/// Sets the scene that the project begins with outside of the editor, and syncs game_modules.hpp if
/// the project has one. An empty path sets none.
[[nodiscard]] VoidResult SetStartupScene(ProjectManager &project, std::string_view virtual_path);

/// Virtual path of a file of the project's own pack from its path on disk; empty for another file.
[[nodiscard]] std::string ProjectVirtualPath(const ProjectManager &project, std::string_view disk);

/// Enables or disables a registered module in .editor/project.json and syncs game_modules.hpp.
[[nodiscard]] VoidResult SetProjectModuleEnabled(ProjectManager &project, std::string_view name,
                                                 bool enabled);

/// Unregisters a module from .editor/project.json, syncs game_modules.hpp, and optionally removes
/// its directory under <source_dir>/modules/<name>/.
[[nodiscard]] VoidResult RemoveProjectModule(ProjectManager &project, std::string_view name,
                                             bool delete_files);

/// Creates one or two C++ files from a template. Refuses to overwrite existing files.
[[nodiscard]] Result<CreatedFilesResult> CreateCppFile(ProjectManager &project,
                                                       const CreateCppFileRequest &req);

} // namespace mosaic::editor
