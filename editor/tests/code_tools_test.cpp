#include <array>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <doctest/doctest.h>

#include <mosaic/app/app.hpp>
#include <mosaic/base/path_arg.hpp>
#include <mosaic/modules/module.hpp>

#include "modules/editor_code/code_module.hpp"
#include "modules/editor_core/asset_hooks.hpp"
#include "modules/editor_core/code_editor.hpp"
#include "modules/editor_core/code_project.hpp"
#include "modules/editor_core/command_registry.hpp"
#include "modules/editor_core/editor_core_module.hpp"
#include "modules/editor_core/project.hpp"
#include "modules/editor_core/project_config.hpp"

namespace {

using namespace mosaic;
using namespace mosaic::editor;
namespace fs = std::filesystem;

[[nodiscard]] std::string Utf8(const fs::path &path) {
  const auto text = path.generic_u8string();
  return std::string(text.begin(), text.end());
}

[[nodiscard]] fs::path Scratch(const char *name) {
  const fs::path dir = PathFromUtf8<fs::path>(EDITOR_TEST_TMP) / name;
  fs::remove_all(dir);
  fs::create_directories(dir);
  return dir;
}

void Write(const fs::path &file, std::string_view text) {
  fs::create_directories(file.parent_path());
  std::ofstream(file, std::ios::binary) << text;
}

[[nodiscard]] std::string ReadAll(const fs::path &file) {
  std::ifstream in(file, std::ios::binary);
  return {(std::istreambuf_iterator<char>(in)), {}};
}

[[nodiscard]] std::string EnginePack(const fs::path &dir) {
  const fs::path engine = dir / "engine";
  Write(engine / "pack.json", R"({"id":"engine","version":"0.2.0","load_order":-100})");
  return Utf8(engine);
}

} // namespace

TEST_CASE("project config: defaults stay inside assets/, validation, and persistence") {
  ProjectConfig def{};
  CHECK(def.AssetDirectory(AssetKind::Scene) == "assets/scenes");
  CHECK(def.AssetDirectory(AssetKind::AnimGraph) == "assets/animations");
  CHECK(def.AssetDirectory(AssetKind::Material) == "assets/materials");
  CHECK(def.AssetDirectory(AssetKind::Prefab) == "assets/prefabs");
  CHECK(def.AssetDirectory(AssetKind::Shader) == "assets/shaders");
  CHECK(def.AssetDirectory(AssetKind::Mesh) == "assets/meshes");
  CHECK(def.AssetDirectory(AssetKind::Texture) == "assets/textures");
  CHECK(def.AssetDirectory(AssetKind::Sound) == "assets/audio");
  CHECK(def.AssetDirectory(AssetKind::Other) == "assets/data");
  CHECK(def.AssetDirectory(AssetKind::Code) == "src");

  CHECK(NormalizeAssetSubdir("assets/levels/campaign").value() == "levels/campaign");
  CHECK(NormalizeAssetSubdir("levels\\campaign/").value() == "levels/campaign");
  CHECK(NormalizeAssetSubdir("assets").value().empty());
  CHECK(NormalizeAssetSubdir("").value().empty());
  CHECK_FALSE(NormalizeAssetSubdir("../escape"));
  CHECK_FALSE(NormalizeAssetSubdir("/abs/path"));
  CHECK_FALSE(NormalizeAssetSubdir("C:/abs/path"));
  CHECK_FALSE(NormalizeAssetSubdir(".hidden"));
  CHECK_FALSE(NormalizeAssetSubdir("scenes//bad"));

  CHECK(NormalizeSourceDir("src").value() == "src");
  CHECK(NormalizeSourceDir("source/gameplay").value() == "source/gameplay");
  CHECK_FALSE(NormalizeSourceDir(""));
  CHECK_FALSE(NormalizeSourceDir("assets"));
  CHECK_FALSE(NormalizeSourceDir("assets/src"));
  CHECK_FALSE(NormalizeSourceDir("mods"));
  CHECK_FALSE(NormalizeSourceDir("build"));
  CHECK_FALSE(NormalizeSourceDir("../src"));
  CHECK_FALSE(NormalizeSourceDir("/src"));

  const fs::path dir = Scratch("config");
  ProjectManager project(EnginePack(dir));
  const fs::path game = dir / "game";
  REQUIRE(project.Create(Utf8(game), "my.game").has_value());

  ProjectConfig cfg = project.Config();
  cfg.asset_dirs.scenes = "assets/levels";
  cfg.asset_dirs.animations = "anim";
  cfg.source_dir = "source";
  REQUIRE(project.SaveConfig(cfg).has_value());
  CHECK(project.Config().AssetDirectory(AssetKind::Scene) == "assets/levels");
  CHECK(project.Config().AssetDirectory(AssetKind::AnimGraph) == "assets/anim");
  CHECK(project.Config().AssetDirectory(AssetKind::Code) == "source");

  CHECK(project.Config().ResolveAssetPath(AssetKind::Scene, "intro", ".scene.json") ==
        "assets/levels/intro.scene.json");
  CHECK(project.Config().ResolveAssetPath(AssetKind::Scene, "custom/intro", ".scene.json") ==
        "custom/intro.scene.json");
  CHECK(project.Config().NextAvailableAssetPath(project, AssetKind::Material, "mat", ".mat.json") ==
        "assets/materials/mat.mat.json");
  Write(game / "assets" / "materials" / "mat.mat.json", "{}");
  CHECK(project.Config().NextAvailableAssetPath(project, AssetKind::Material, "mat", ".mat.json") ==
        "assets/materials/mat_2.mat.json");

  // Reopen verifies round-trip persistence.
  REQUIRE(project.Open(Utf8(game)).has_value());
  CHECK(project.Config().AssetDirectory(AssetKind::Scene) == "assets/levels");
  CHECK(project.Config().source_dir == "source");

  // ListPackFiles skips top-level build/ and cmake-build-*/ directories.
  Write(game / "build" / "dev" / "ignored.txt", "ignored");
  Write(game / "cmake-build-debug" / "ignored2.txt", "ignored");
  Write(game / "source" / "main.cpp", "");
  const auto files = project.Files();
  REQUIRE(files.has_value());
  CHECK(std::ranges::contains(*files, std::string("source/main.cpp")));
  CHECK_FALSE(std::ranges::contains(*files, std::string("build/dev/ignored.txt")));
  CHECK_FALSE(std::ranges::contains(*files, std::string("cmake-build-debug/ignored2.txt")));
}

TEST_CASE("code editor: config persistence, presets, argument expansion, and launching") {
  const fs::path dir = Scratch("code_editor");
  const std::string cfg_file = Utf8(dir / "state" / "code_editor.json");

  CodeEditorService service;
  CHECK_FALSE(service.IsConfigured());
  CHECK_FALSE(service.OpenProject(Utf8(dir)));

  REQUIRE(service.SetSettingsFile(cfg_file).has_value());
  CHECK_FALSE(service.IsConfigured());

  CHECK(DefaultFileArgsForEditor("C:/Apps/Code.exe") ==
        std::vector<std::string>{"{project}", "-g", "{file}:{line}"});
  CHECK(DefaultFileArgsForEditor("C:/Apps/clion64.exe") ==
        std::vector<std::string>{"{project}", "--line", "{line}", "{file}"});
  CHECK(DefaultFileArgsForEditor("C:/VS/devenv.exe") ==
        std::vector<std::string>{"/Edit", "{file}"});
  CHECK(DefaultFileArgsForEditor("notepad++.exe") ==
        std::vector<std::string>{"-n{line}", "{file}"});
  CHECK(DefaultProjectArgsForEditor("notepad++.exe") ==
        std::vector<std::string>{"-openFoldersAsWorkspace", "{project}"});

  const std::vector<std::string> parsed = SplitArgsLine(R"(-g "{file}:{line}" "a b")");
  CHECK(parsed == std::vector<std::string>{"-g", "{file}:{line}", "a b"});
  CHECK(JoinArgsLine(parsed) == R"(-g {file}:{line} "a b")");

  platform::ProcessDesc last{};
  service.SetLauncher([&](const platform::ProcessDesc &desc) -> VoidResult {
    last = desc;
    return {};
  });
  CodeEditorConfig cfg{.executable = "C:/Tools/Code.exe", .mosaic_sdk_dir = "D:/SDK"};
  REQUIRE(service.SetConfig(cfg).has_value());

  REQUIRE(service.OpenProject("D:/MyGame").has_value());
  CHECK(last.program == "C:/Tools/Code.exe");
  CHECK(last.args == std::vector<std::string>{"D:/MyGame"});
  CHECK(last.working_directory == "D:/MyGame");

  REQUIRE(service.OpenFile("D:/MyGame", "D:/MyGame/src/main.cpp", 42u).has_value());
  CHECK(last.args == std::vector<std::string>{"D:/MyGame", "-g", "D:/MyGame/src/main.cpp:42"});

  // Reloading preserves everything.
  CodeEditorService reloaded;
  REQUIRE(reloaded.SetSettingsFile(cfg_file).has_value());
  CHECK(reloaded.Config() == cfg);
}

TEST_CASE("code project: scaffolding, modules, validation, and C++ templates") {
  const fs::path dir = Scratch("scaffold");
  ProjectManager project(EnginePack(dir));
  const fs::path game = dir / "game";
  REQUIRE(project.Create(Utf8(game), "my.game").has_value());

  ProjectConfig cfg = project.Config();
  cfg.source_dir = "source";
  REQUIRE(project.SaveConfig(cfg).has_value());

  CHECK_FALSE(InspectCodeProject(project).IsInitialized());
  REQUIRE(InitializeCodeProject(project, {.sdk_prefix = "D:/Mosaic/editor/.sdk"}).has_value());
  CHECK(InspectCodeProject(project).IsInitialized());
  CHECK(fs::is_regular_file(game / "CMakeLists.txt"));
  CHECK(fs::is_regular_file(game / "CMakePresets.json"));
  CHECK(fs::is_regular_file(game / "game.json"));
  CHECK(fs::is_regular_file(game / "source" / "game.cpp"));
  CHECK(fs::is_regular_file(game / "source" / "game_modules.hpp"));
  CHECK(ReadAll(game / "CMakeLists.txt").find("source/*.cpp") != std::string::npos);
  const std::string presets = ReadAll(game / "CMakePresets.json");
  CHECK(presets.contains("\"CMAKE_CXX_COMPILER\": \"" EDITOR_CXX_COMPILER "\""));
  CHECK(presets.contains("\"CMAKE_BUILD_TYPE\": \"" EDITOR_BUILD_TYPE "\""));

  // Module validation helpers.
  CHECK_FALSE(ValidateModuleName("BadName"));
  CHECK_FALSE(ValidateModuleName("class"));
  CHECK_FALSE(ValidateModuleId("Game.Bad"));
  CHECK_FALSE(ValidateCppStem("123bad"));
  CHECK(ToPascalCase("player_combat") == "PlayerCombat");

  // Create two modules with a dependency.
  const auto m1 = CreateProjectModule(project, {.name = "core_stats",
                                                .id = "game.core_stats",
                                                .include_component = true,
                                                .include_system = false});
  REQUIRE_MESSAGE(m1.has_value(), m1.error().message);
  const auto m2 = CreateProjectModule(project, {.name = "combat",
                                                .id = "game.combat",
                                                .deps = {"game.core_stats"},
                                                .include_component = true,
                                                .include_system = true});
  REQUIRE_MESSAGE(m2.has_value(), m2.error().message);
  CHECK(project.Config().modules.size() == 2u);
  CHECK(ValidateProjectModules(project.Config()).has_value());
  const std::string hdr = ReadAll(game / "source" / "game_modules.hpp");
  CHECK(hdr.find("modules/core_stats/core_stats_module.hpp") != std::string::npos);
  CHECK(hdr.find("modules/combat/combat_module.hpp") != std::string::npos);

  // The program that runs the project without the editor.
  CHECK(fs::is_regular_file(game / "standalone" / "main.cpp"));
  CHECK(hdr.contains("kStartupScene = \"\";"));
  const std::string scene = "assets/scenes/start.scene.json";
  CHECK(ProjectVirtualPath(project, Utf8(game / "assets" / "scenes" / "start.scene.json")) ==
        scene);
  CHECK(ProjectVirtualPath(project, Utf8(dir / "start.scene.json")).empty());
  CHECK(ProjectVirtualPath(project, "").empty());
  REQUIRE(SetStartupScene(project, scene).has_value());
  CHECK(ReadAll(game / "source" / "game_modules.hpp").contains("= \"" + scene + "\";"));
  project.ReloadConfig();
  CHECK(project.Config().startup_scene == scene);

  // Disabling a dependency breaks validation and is refused.
  CHECK_FALSE(SetProjectModuleEnabled(project, "core_stats", false).has_value());
  REQUIRE(SetProjectModuleEnabled(project, "combat", false).has_value());
  CHECK(ReadAll(game / "source" / "game_modules.hpp").find("combat_module.hpp") ==
        std::string::npos);

  // Removing with delete_files removes the directory.
  REQUIRE(RemoveProjectModule(project, "combat", true).has_value());
  CHECK_FALSE(fs::exists(game / "source" / "modules" / "combat"));
  CHECK(project.Config().modules.size() == 1u);

  // Detect cycle in ValidateProjectModules.
  ProjectConfig cyclic = project.Config();
  cyclic.modules = {
      {.name = "a", .id = "game.a", .version = "0.1.0", .deps = {"game.b"}, .enabled = true},
      {.name = "b", .id = "game.b", .version = "0.1.0", .deps = {"game.a"}, .enabled = true},
  };
  CHECK_FALSE(ValidateProjectModules(cyclic).has_value());

  // All 5 C++ file templates work and refuse overwrite.
  const std::array<CppFileTemplate, 5> templates{
      CppFileTemplate::SourceAndHeader, CppFileTemplate::HeaderOnly, CppFileTemplate::SourceOnly,
      CppFileTemplate::ComponentHeader, CppFileTemplate::SystemPair};
  for (size_t i = 0u; i < templates.size(); ++i) {
    const std::string stem = "Item" + std::to_string(i);
    const auto res = CreateCppFile(
        project,
        {.stem = stem, .directory = "source", .namespace_name = "game", .tmpl = templates[i]});
    REQUIRE_MESSAGE(res.has_value(), res.error().message);
    CHECK_FALSE(res->virtual_paths.empty());
  }
  CHECK_FALSE(
      CreateCppFile(project,
                    {.stem = "Item0", .directory = "source", .tmpl = CppFileTemplate::HeaderOnly})
          .has_value());
}

TEST_CASE("editor.code module activates, registers commands and hooks, and deactivates cleanly") {
  const fs::path dir = Scratch("module");
  auto app = App::Create({.install_crash_handler = false, .log_to_console = false});
  REQUIRE(app.has_value());
  ProjectManager project(EnginePack(dir));
  REQUIRE(app->Provide(&project));

  const std::array catalog{EditorCoreModule(), EditorCodeModule()};
  ModuleManager modules;
  REQUIRE(modules.ActivateModules(*app, catalog).has_value());

  CommandRegistry &commands = *app->Query<CommandRegistry>();
  CHECK(commands.Find("code.settings") != nullptr);
  CHECK(commands.Find("code.modules") != nullptr);
  CHECK(commands.Find("code.new_module") != nullptr);
  CHECK(commands.Find("code.new_cpp_file") != nullptr);
  CHECK(commands.Find("code.open_project") != nullptr);
  CHECK(commands.Find("code.init_project") != nullptr);
  AssetHooks &hooks = *app->Query<AssetHooks>();
  CHECK(hooks.open_new_cpp_file != nullptr);
  CHECK(hooks.open_new_module != nullptr);
  CHECK(hooks.open_project_settings != nullptr);

  REQUIRE(modules.DeactivateAll(*app).has_value());
}
