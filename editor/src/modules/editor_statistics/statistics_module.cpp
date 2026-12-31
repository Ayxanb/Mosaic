#include "modules/editor_statistics/statistics_module.hpp"

#include <IconsLucide.h>

#include <mosaic/app/app.hpp>

#include "host/ui_frame.hpp"
#include "host/ui_registry.hpp"
#include "modules/editor_statistics/statistics_panels.hpp"
#include "modules/editor_theme/theme_service.hpp"

namespace mosaic::editor {

namespace {

constexpr const char *kStatistics = "statistics";
constexpr const char *kMemory = "memory";

VoidResult Deactivate(App &app) {
  if (UiRegistry *panels = app.Query<UiRegistry>()) {
    panels->RemovePanel(kStatistics);
    panels->RemovePanel(kMemory);
  }
  return {};
}

VoidResult Activate(App &app) {
  auto *panels = app.Query<UiRegistry>();
  const auto *theme = app.Query<ThemeService>();
  if (!panels || !theme) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                 "editor.statistics needs the services of the editor host"});
  }
  MOSAIC_TRY(panels->AddPanel(
      {.id = kStatistics,
       .title = "Statistics",
       .icon = ICON_LC_SIGMA,
       .area = PanelArea::Right,
       .draw = [theme](UiFrame &frame) { DrawStatistics(frame.GetApp(), theme->Current()); }}));
  VoidResult added = panels->AddPanel(
      {.id = kMemory,
       .title = "Memory",
       .icon = ICON_LC_MEMORY_STICK,
       .area = PanelArea::Right,
       .draw = [theme](UiFrame &frame) { DrawMemory(frame.GetApp(), theme->Current()); }});
  if (!added) {
    panels->RemovePanel(kStatistics);
  }
  return added;
}

} // namespace

ModuleDesc EditorStatisticsModule() {
  return {.id = "editor.statistics",
          .version = {0, 1, 0},
          .host_api = HostApiRange(),
          .deps = {{.id = "editor.core"}},
          .activate = &Activate,
          .deactivate = &Deactivate};
}

} // namespace mosaic::editor
