#include "modules/editor_inspector/inspector_module.hpp"

#include <IconsLucide.h>

#include <mosaic/app/app.hpp>

#include "host/ui_frame.hpp"
#include "host/ui_registry.hpp"
#include "modules/editor_core/command_registry.hpp"
#include "modules/editor_core/scene_document.hpp"
#include "modules/editor_core/selection.hpp"
#include "modules/editor_inspector/inspector_panel.hpp"
#include "modules/editor_theme/theme_service.hpp"

namespace mosaic::editor {

namespace {

constexpr const char *kPanel = "inspector";
constexpr const char *kAddCommand = "entity.add_component";

VoidResult Deactivate(App &app) {
  if (CommandRegistry *commands = app.Query<CommandRegistry>())
    commands->Remove(kAddCommand);
  if (UiRegistry *panels = app.Query<UiRegistry>())
    panels->RemovePanel(kPanel);
  app.RemoveResource<InspectorPanel>();
  return {};
}

VoidResult Activate(App &app) {
  auto *document = app.Query<SceneDocument>();
  auto *directory = app.Query<EntityDirectory>();
  auto *selection = app.Query<SelectionService>();
  auto *types = app.Query<serialize::TypeRegistry>();
  auto *undo = app.Query<UndoStack>();
  auto *commands = app.Query<CommandRegistry>();
  auto *panels = app.Query<UiRegistry>();
  if (!document || !directory || !selection || !types || !undo || !commands || !panels) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                 "editor.inspector needs editor.core and a UiRegistry on the App"});
  }
  // Nothing of another owner may be taken away if a name is in use.
  if (panels->FindPanel(kPanel) != nullptr || commands->Find(kAddCommand) != nullptr) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "the inspector's panel or command already exists"});
  }
  MOSAIC_TRY_ASSIGN(InspectorPanel *const panel,
                    app.EmplaceResource<InspectorPanel>(
                        EditContext{*document, *directory, *selection, *types}, *undo));
  VoidResult added = panels->AddPanel({.id = kPanel,
                                       .title = "Inspector",
                                       .icon = ICON_LC_SLIDERS_HORIZONTAL,
                                       .area = PanelArea::Right,
                                       .draw = [panel](UiFrame &ui) {
                                         App &app = ui.GetApp();
                                         panel->Draw(app, app.Query<ThemeService>()->Current());
                                       }});
  if (added) {
    added = commands->Add(
        {.id = kAddCommand,
         .title = "Add Component",
         .category = "Entity",
         .icon = ICON_LC_PLUS,
         .enabled = [](App &app) { return !app.Query<SelectionService>()->IsEmpty(); },
         .needs = "Select an entity first.",
         .run = [](App &app) -> VoidResult {
           app.Query<InspectorPanel>()->RequestAddComponent();
           return {};
         }});
  }
  if (!added)
    (void)Deactivate(app);
  return added;
}

} // namespace

ModuleDesc EditorInspectorModule() {
  return {.id = "editor.inspector",
          .version = {0, 1, 0},
          .host_api = HostApiRange(),
          .deps = {{.id = "editor.core"}},
          .activate = &Activate,
          .deactivate = &Deactivate};
}

} // namespace mosaic::editor
