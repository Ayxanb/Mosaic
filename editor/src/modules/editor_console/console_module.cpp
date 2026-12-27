#include "modules/editor_console/console_module.hpp"

#include <IconsLucide.h>

#include <mosaic/app/app.hpp>

#include "host/ui_frame.hpp"
#include "host/ui_registry.hpp"
#include "modules/editor_console/console_panel.hpp"
#include "modules/editor_core/command_registry.hpp"
#include "modules/editor_core/log_store.hpp"
#include "modules/editor_theme/theme_service.hpp"

namespace mosaic::editor {

namespace {

constexpr const char *kPanel = "console";
constexpr const char *kClearCommand = "console.clear";

VoidResult Deactivate(App &app) {
  if (CommandRegistry *commands = app.Query<CommandRegistry>()) {
    commands->Remove(kClearCommand);
  }
  if (UiRegistry *panels = app.Query<UiRegistry>()) {
    panels->RemovePanel(kPanel);
  }
  app.RemoveResource<ConsolePanel>();
  return {};
}

VoidResult Activate(App &app) {
  auto *panels = app.Query<UiRegistry>();
  auto *commands = app.Query<CommandRegistry>();
  if (!panels || !commands || !app.Query<ThemeService>() || !app.Query<LogStore>()) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument,
              "editor.console needs editor.core and the host's services on the App"});
  }
  if (panels->FindPanel(kPanel) != nullptr) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "the console panel already exists"});
  }
  MOSAIC_TRY_ASSIGN(ConsolePanel *const panel, app.EmplaceResource<ConsolePanel>(app));
  const auto added = [&]() -> VoidResult {
    MOSAIC_TRY(panels->AddPanel({.id = kPanel,
                                 .title = "Console",
                                 .icon = ICON_LC_TERMINAL,
                                 .area = PanelArea::Bottom,
                                 .draw = [panel](UiFrame &frame) { panel->Draw(frame); }}));
    return commands->Add({.id = kClearCommand,
                          .title = "Clear Console",
                          .category = "View",
                          .icon = ICON_LC_TRASH_2,
                          .run = [](App &running) -> VoidResult {
                            if (auto *store = running.Query<LogStore>()) {
                              store->Clear();
                            }
                            return {};
                          }});
  }();
  if (!added) {
    (void)Deactivate(app);
  }
  return added;
}

} // namespace

ModuleDesc EditorConsoleModule() {
  return {.id = "editor.console",
          .version = {0, 1, 0},
          .host_api = HostApiRange(),
          .deps = {{.id = "editor.core"}},
          .activate = &Activate,
          .deactivate = &Deactivate};
}

} // namespace mosaic::editor
