#include "modules/editor_code/code_module.hpp"

#include <algorithm>

#include <IconsLucide.h>

#include <mosaic/app/app.hpp>

#include "host/ui_frame.hpp"
#include "host/ui_registry.hpp"
#include "modules/editor_code/code_tools.hpp"
#include "modules/editor_core/asset_hooks.hpp"
#include "modules/editor_core/code_editor.hpp"
#include "modules/editor_core/command_registry.hpp"
#include "modules/editor_core/project.hpp"
#include "modules/editor_theme/theme_service.hpp"

namespace mosaic::editor {

namespace {

constexpr const char *kOverlay = "code.tools";
constexpr const char *kCommands[] = {
    "code.settings",     "code.modules",      "code.new_module",
    "code.new_cpp_file", "code.open_project", "code.init_project",
};

[[nodiscard]] bool HasProject(App &app) { return app.Query<ProjectManager>()->IsOpen(); }

VoidResult Deactivate(App &app) {
  if (CommandRegistry *commands = app.Query<CommandRegistry>()) {
    for (const char *id : kCommands) {
      commands->Remove(id);
    }
  }
  if (AssetHooks *hooks = app.Query<AssetHooks>()) {
    hooks->open_new_cpp_file = nullptr;
    hooks->open_new_module = nullptr;
    hooks->open_project_settings = nullptr;
  }
  if (UiRegistry *panels = app.Query<UiRegistry>()) {
    panels->RemoveOverlay(kOverlay);
  }
  app.RemoveResource<CodeTools>();
  return {};
}

VoidResult Activate(App &app) {
  auto *commands = app.Query<CommandRegistry>();
  auto *panels = app.Query<UiRegistry>();
  auto *project = app.Query<ProjectManager>();
  auto *code_editor = app.Query<CodeEditorService>();
  if (!commands || !project || !code_editor) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "editor.code needs editor.core (ProjectManager, CommandRegistry, CodeEditorService)"});
  }
  if (std::ranges::any_of(kCommands,
                          [&](const char *id) { return commands->Find(id) != nullptr; })) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "code tool commands already exist"});
  }
  MOSAIC_TRY_ASSIGN(CodeTools *const tools, app.EmplaceResource<CodeTools>(app));
  const auto added = [&]() -> VoidResult {
    MOSAIC_TRY(commands->Add({.id = kCommands[0],
                              .title = "Project & Code Settings...",
                              .category = "Project",
                              .icon = ICON_LC_SETTINGS,
                              .checked = [tools](App &) { return tools->IsSettingsOpen(); },
                              .run = [tools](App &) -> VoidResult {
                                tools->OpenSettings(tools->ActiveTab());
                                return {};
                              }}));
    MOSAIC_TRY(commands->Add({.id = kCommands[1],
                              .title = "Project Modules...",
                              .category = "Code",
                              .icon = ICON_LC_BLOCKS,
                              .enabled = &HasProject,
                              .needs = "Open a project first.",
                              .run = [tools](App &) -> VoidResult {
                                tools->OpenSettings(2);
                                return {};
                              }}));
    MOSAIC_TRY(commands->Add({.id = kCommands[2],
                              .title = "New Module...",
                              .category = "Code",
                              .icon = ICON_LC_PUZZLE,
                              .enabled = &HasProject,
                              .needs = "Open a project first.",
                              .run = [tools](App &) -> VoidResult {
                                tools->OpenNewModule();
                                return {};
                              }}));
    MOSAIC_TRY(commands->Add({.id = kCommands[3],
                              .title = "New C++ File...",
                              .category = "Code",
                              .icon = ICON_LC_FILE_CODE_2,
                              .enabled = &HasProject,
                              .needs = "Open a project first.",
                              .run = [tools](App &) -> VoidResult {
                                tools->OpenNewCppFile({});
                                return {};
                              }}));
    MOSAIC_TRY(commands->Add({.id = kCommands[4],
                              .title = "Open Project in Code Editor",
                              .category = "Code",
                              .icon = ICON_LC_EXTERNAL_LINK,
                              .enabled = &HasProject,
                              .needs = "Open a project first.",
                              .run = [tools](App &) -> VoidResult {
                                tools->OpenProjectInEditor();
                                return {};
                              }}));
    MOSAIC_TRY(commands->Add({.id = kCommands[5],
                              .title = "Initialize C++ Project",
                              .category = "Code",
                              .icon = ICON_LC_WRENCH,
                              .enabled = &HasProject,
                              .needs = "Open a project first.",
                              .run = [tools](App &) -> VoidResult {
                                tools->InitializeProject();
                                return {};
                              }}));
    if (auto *hooks = app.Query<AssetHooks>()) {
      hooks->open_new_cpp_file = [tools](const std::string &dir) { tools->OpenNewCppFile(dir); };
      hooks->open_new_module = [tools] { tools->OpenNewModule(); };
      hooks->open_project_settings = [tools](int tab) { tools->OpenSettings(tab); };
    }
    if (panels != nullptr) {
      if (app.Query<ThemeService>() == nullptr) {
        return std::unexpected(
            Error{ErrorCategory::InvalidArgument, "editor.code needs a ThemeService on the App"});
      }
      return panels->AddOverlay(
          {.id = kOverlay, .order = 20, .draw = [tools](UiFrame &) { tools->Draw(); }});
    }
    return {};
  }();
  if (!added) {
    (void)Deactivate(app);
  }
  return added;
}

} // namespace

ModuleDesc EditorCodeModule() {
  return {.id = "editor.code",
          .version = {0, 1, 0},
          .host_api = HostApiRange(),
          .deps = {{.id = "editor.core"}},
          .activate = &Activate,
          .deactivate = &Deactivate};
}

} // namespace mosaic::editor
