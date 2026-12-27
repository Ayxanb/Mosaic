#include "modules/editor_ai_debug/ai_debug_module.hpp"

#include <IconsLucide.h>

#include <mosaic/app/app.hpp>

#include "host/ui_frame.hpp"
#include "host/ui_registry.hpp"
#include "modules/editor_ai_debug/behavior_tree_panel.hpp"
#include "modules/editor_theme/theme_service.hpp"

namespace mosaic::editor {

namespace {

constexpr const char *kTreePanel = "behavior_tree";

VoidResult Deactivate(App &app) {
  if (UiRegistry *panels = app.Query<UiRegistry>()) {
    panels->RemovePanel(kTreePanel);
  }
  app.RemoveResource<BehaviorTreePanel>();
  return {};
}

VoidResult Activate(App &app) {
  auto *panels = app.Query<UiRegistry>();
  if (!panels || !app.Query<ThemeService>()) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument,
              "editor.ai_debug needs editor.core and the host's services on the App"});
  }
  if (panels->FindPanel(kTreePanel) != nullptr) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "the behavior tree panel already exists"});
  }
  MOSAIC_TRY_ASSIGN(BehaviorTreePanel *const tree, app.EmplaceResource<BehaviorTreePanel>(app));
  const VoidResult added = panels->AddPanel({.id = kTreePanel,
                                             .title = "Behavior Tree",
                                             .icon = ICON_LC_NETWORK,
                                             .area = PanelArea::Bottom,
                                             .draw = [tree](UiFrame &) { tree->Draw(); }});
  if (!added) {
    (void)Deactivate(app);
  }
  return added;
}

} // namespace

ModuleDesc EditorAiDebugModule() {
  return {.id = "editor.ai_debug",
          .version = {0, 1, 0},
          .host_api = HostApiRange(),
          .deps = {{.id = "editor.core"}},
          .activate = &Activate,
          .deactivate = &Deactivate};
}

} // namespace mosaic::editor
