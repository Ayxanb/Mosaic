#include "modules/editor_theme_studio/theme_studio_module.hpp"

#include <IconsLucide.h>

#include <mosaic/app/app.hpp>

#include "host/editor_services.hpp"
#include "host/ui_frame.hpp"
#include "host/ui_registry.hpp"
#include "modules/editor_core/command_registry.hpp"
#include "modules/editor_core/file_dialogs.hpp"
#include "modules/editor_core/unsaved_changes.hpp"
#include "modules/editor_theme_studio/theme_studio.hpp"

namespace mosaic::editor {

namespace {

constexpr const char *kCommand = "theme.studio";
constexpr const char *kOverlay = "theme_studio";

VoidResult Deactivate(App &app) {
  if (CommandRegistry *commands = app.Query<CommandRegistry>()) {
    commands->Remove(kCommand);
  }
  if (UnsavedChanges *unsaved = app.Query<UnsavedChanges>()) {
    unsaved->Remove(ThemeStudio::kDocument);
  }
  if (UiRegistry *panels = app.Query<UiRegistry>()) {
    panels->RemoveOverlay(kOverlay);
  }
  app.RemoveResource<ThemeStudio>();
  return {};
}

VoidResult Activate(App &app) {
  auto *commands = app.Query<CommandRegistry>();
  auto *panels = app.Query<UiRegistry>();
  auto *unsaved = app.Query<UnsavedChanges>();
  auto *theme = app.Query<ThemeService>();
  auto *content = app.Query<EditorContent>();
  const auto *paths = app.Query<EditorPaths>();
  if (!commands || !panels || !unsaved || !theme || !content || !paths) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument,
              "editor.theme_studio needs editor.core and the host's services on the App"});
  }
  // Nothing of another owner may be taken away if the name is in use.
  if (commands->Find(kCommand) != nullptr) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "the command theme.studio already exists"});
  }
  MOSAIC_TRY_ASSIGN(ThemeStudio *const studio,
                    app.EmplaceResource<ThemeStudio>(
                        ThemeStudio::Services{.app = app,
                                              .theme = *theme,
                                              .unsaved = *unsaved,
                                              .dialogs = app.Query<FileDialogs>()},
                        ThemeLibrary(content->assets, paths->user + "/theme_mods"), paths->state));
  const auto added = [&]() -> VoidResult {
    MOSAIC_TRY(panels->AddOverlay(
        {.id = kOverlay, .order = 10, .draw = [studio](UiFrame &) { studio->Draw(); }}));
    MOSAIC_TRY(unsaved->Add({.id = ThemeStudio::kDocument,
                             .title = [studio] { return studio->Tokens().name; },
                             .is_dirty = [studio] { return studio->IsDirty(); },
                             .save = [studio]() -> Result<bool> {
                               MOSAIC_TRY(studio->Save());
                               return true;
                             }}));
    return commands->Add({.id = kCommand,
                          .title = "Theme Studio",
                          .category = "Theme",
                          .icon = ICON_LC_PALETTE,
                          .checked = [studio](App &) { return studio->IsOpen(); },
                          .run = [studio](App &) -> VoidResult {
                            studio->Toggle();
                            return {};
                          }});
  }();
  if (!added) {
    (void)Deactivate(app);
  }
  return added;
}

} // namespace

ModuleDesc EditorThemeStudioModule() {
  return {.id = "editor.theme_studio",
          .version = {0, 1, 0},
          .host_api = HostApiRange(),
          .deps = {{.id = "editor.core"}},
          .activate = &Activate,
          .deactivate = &Deactivate};
}

} // namespace mosaic::editor
