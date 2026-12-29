#include "modules/editor_anim_graph/anim_graph_module.hpp"

#include <IconsLucide.h>

#include <mosaic/app/app.hpp>

#include "host/ui_frame.hpp"
#include "host/ui_registry.hpp"
#include "modules/editor_anim_graph/anim_graph_panel.hpp"
#include "modules/editor_core/asset_hooks.hpp"
#include "modules/editor_core/command_registry.hpp"
#include "modules/editor_core/unsaved_changes.hpp"
#include "modules/editor_theme/theme_service.hpp"

namespace mosaic::editor {

namespace {

constexpr const char *kGraphPanel = "anim_graph";
constexpr const char *kUpdate = "anim_graph.update";

VoidResult Deactivate(App &app) {
  if (CommandRegistry *commands = app.Query<CommandRegistry>()) {
    if (auto *graph = app.Query<AnimGraphPanel>()) {
      commands->ClearFocused(graph);
    }
  }
  if (AssetHooks *hooks = app.Query<AssetHooks>()) {
    hooks->open_anim_graph = nullptr;
  }
  if (UnsavedChanges *unsaved = app.Query<UnsavedChanges>()) {
    unsaved->Remove(kGraphPanel);
  }
  if (UiRegistry *panels = app.Query<UiRegistry>()) {
    panels->RemovePanel(kGraphPanel);
    panels->RemoveOverlay(kUpdate);
  }
  app.RemoveResource<AnimGraphPanel>();
  return {};
}

VoidResult Activate(App &app) {
  auto *panels = app.Query<UiRegistry>();
  auto *unsaved = app.Query<UnsavedChanges>();
  if (!panels || !unsaved || !app.Query<ThemeService>()) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument,
              "editor.anim_graph needs editor.core and the host's services on the App"});
  }
  if (panels->FindPanel(kGraphPanel) != nullptr) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "the animation graph panel already exists"});
  }
  MOSAIC_TRY_ASSIGN(AnimGraphPanel *const graph, app.EmplaceResource<AnimGraphPanel>(app));
  const auto added = [&]() -> VoidResult {
    MOSAIC_TRY(panels->AddPanel({.id = kGraphPanel,
                                 .title = "Animation Graph",
                                 .icon = ICON_LC_WORKFLOW,
                                 .area = PanelArea::Bottom,
                                 .draw = [graph](UiFrame &) { graph->Draw(); }}));
    if (auto *hooks = app.Query<AssetHooks>()) {
      hooks->open_anim_graph = [graph](const std::string &path) { graph->Open(path); };
    }
    MOSAIC_TRY(
        panels->AddOverlay({.id = kUpdate, .draw = [graph](UiFrame &) { graph->Update(); }}));
    return unsaved->Add(
        {.id = kGraphPanel,
         .title = [graph] { return graph->Document().Path(); },
         .is_dirty = [graph] { return graph->Document().IsDirty(); },
         .save = [graph]() -> Result<bool> {
           MOSAIC_TRY(graph->Save());
           return true;
         },
         .renamed = [graph](const AssetRename &rename) { graph->Renamed(rename); },
         .copy = {.path = [graph] { return graph->Document().Path(); },
                  .revision = [graph] { return graph->Document().History().Changes(); },
                  .write =
                      [graph](const std::string &file) {
                        return graph->Document().WriteCopy(file);
                      },
                  .restore =
                      [graph](const std::string &file, const std::string &path) {
                        return graph->RestoreCopy(file, path);
                      }}});
  }();
  if (!added) {
    (void)Deactivate(app);
  }
  return added;
}

} // namespace

ModuleDesc EditorAnimGraphModule() {
  return {.id = "editor.anim_graph",
          .version = {0, 1, 0},
          .host_api = HostApiRange(),
          .deps = {{.id = "editor.core"}},
          .activate = &Activate,
          .deactivate = &Deactivate};
}

} // namespace mosaic::editor
