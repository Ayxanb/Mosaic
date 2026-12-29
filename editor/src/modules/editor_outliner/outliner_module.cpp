#include "modules/editor_outliner/outliner_module.hpp"

#include <IconsLucide.h>

#include <mosaic/app/app.hpp>

#include "host/ui_registry.hpp"
#include "modules/editor_core/command_registry.hpp"
#include "modules/editor_core/scene_document.hpp"
#include "modules/editor_core/selection.hpp"
#include "modules/editor_outliner/outliner_panel.hpp"

namespace mosaic::editor {

namespace {

constexpr const char *kPanel = "outliner";
constexpr const char *kCommands[] = {"entity.create", "entity.create_child", "entity.rename"};

[[nodiscard]] bool HasSelection(App &app) { return !app.Query<SelectionService>()->IsEmpty(); }

[[nodiscard]] VoidResult AddCommands(CommandRegistry &commands) {
  MOSAIC_TRY(commands.Add(
      {.id = kCommands[0],
       .title = "Create Entity",
       .category = "Entity",
       .icon = ICON_LC_PLUS,
       .run = [](App &app) { return app.Query<OutlinerPanel>()->Create(EditId::None); }}));
  MOSAIC_TRY(commands.Add({.id = kCommands[1],
                           .title = "Create Child Entity",
                           .category = "Entity",
                           .icon = ICON_LC_PLUS,
                           .enabled = &HasSelection,
                           .needs = "Select an entity first.",
                           .run = [](App &app) {
                             return app.Query<OutlinerPanel>()->Create(
                                 app.Query<SelectionService>()->Primary());
                           }}));
  return commands.Add({.id = kCommands[2],
                       .title = "Rename Entity",
                       .category = "Entity",
                       .icon = ICON_LC_PENCIL,
                       .shortcut = KeyChord{.key = input::Keys::F2},
                       .enabled = &HasSelection,
                       .needs = "Select an entity first.",
                       .run = [](App &app) -> VoidResult {
                         app.Query<OutlinerPanel>()->RequestRename();
                         return {};
                       }});
}

VoidResult Deactivate(App &app) {
  if (CommandRegistry *commands = app.Query<CommandRegistry>()) {
    for (const char *id : kCommands)
      commands->Remove(id);
  }
  if (UiRegistry *panels = app.Query<UiRegistry>())
    panels->RemovePanel(kPanel);
  app.RemoveResource<OutlinerPanel>();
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
                                 "editor.outliner needs editor.core and a UiRegistry on the App"});
  }
  // Nothing of another owner may be taken away if a name is in use.
  if (panels->FindPanel(kPanel) != nullptr ||
      std::ranges::any_of(kCommands, [&](const char *id) { return commands->Find(id); })) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "the outliner's panel or commands already exist"});
  }
  MOSAIC_TRY_ASSIGN(OutlinerPanel *const panel,
                    app.EmplaceResource<OutlinerPanel>(
                        EditContext{*document, *directory, *selection, *types}, *undo, *commands));
  VoidResult added = panels->AddPanel({.id = kPanel,
                                       .title = "Outliner",
                                       .icon = ICON_LC_LIST_TREE,
                                       .area = PanelArea::Sidebar,
                                       .draw = [panel](UiFrame &ui) { panel->Draw(ui); }});
  if (added)
    added = AddCommands(*commands);
  if (!added)
    (void)Deactivate(app);
  return added;
}

} // namespace

ModuleDesc EditorOutlinerModule() {
  return {.id = "editor.outliner",
          .version = {0, 1, 0},
          .host_api = HostApiRange(),
          .deps = {{.id = "editor.core"}},
          .activate = &Activate,
          .deactivate = &Deactivate};
}

} // namespace mosaic::editor
