#include "modules/editor_profiler/profiler_module.hpp"

#include <algorithm>

#include <IconsLucide.h>

#include <mosaic/app/app.hpp>

#include "host/editor_services.hpp"
#include "host/ui_frame.hpp"
#include "host/ui_registry.hpp"
#include "modules/editor_core/command_registry.hpp"
#include "modules/editor_profiler/profiler_panel.hpp"
#include "modules/editor_theme/imgui_style.hpp"
#include "modules/editor_theme/theme_service.hpp"

namespace mosaic::editor {

namespace {

constexpr const char *kPanel = "profiler";
constexpr const char *kRecorder = "profiler.record";
constexpr const char *kStage = "FrameUpdate";
constexpr const char *kSystem = "editor.profiler.graph";
constexpr const char *kCommands[] = {"profiler.pause", "profiler.capture"};

[[nodiscard]] VoidResult AddCommands(CommandRegistry &commands) {
  MOSAIC_TRY(
      commands.Add({.id = kCommands[0],
                    .title = "Pause Profiler",
                    .category = "Profiler",
                    .icon = ICON_LC_PAUSE,
                    .checked = [](App &app) { return app.Query<ProfilerPanel>()->IsPaused(); },
                    .run = [](App &app) -> VoidResult {
                      auto &panel = *app.Query<ProfilerPanel>();
                      panel.SetPaused(!panel.IsPaused());
                      return {};
                    }}));
  return commands.Add({.id = kCommands[1],
                       .title = "Capture Frame with RenderDoc",
                       .category = "Profiler",
                       .icon = ICON_LC_CAMERA,
                       .enabled = [](App &app) { return app.Query<ProfilerPanel>()->CanCapture(); },
                       .needs = "RenderDoc is not loaded in the editor.",
                       .run = [](App &app) { return app.Query<ProfilerPanel>()->Capture(); }});
}

VoidResult Deactivate(App &app) {
  if (CommandRegistry *commands = app.Query<CommandRegistry>()) {
    for (const char *id : kCommands) {
      commands->Remove(id);
    }
  }
  if (UiRegistry *panels = app.Query<UiRegistry>()) {
    panels->RemovePanel(kPanel);
    panels->RemoveOverlay(kRecorder);
  }
  (void)app.MainSchedule().RemoveSystem(kStage, kSystem);
  app.RemoveResource<ProfilerPanel>();
  return {};
}

VoidResult Activate(App &app) {
  auto *commands = app.Query<CommandRegistry>();
  auto *panels = app.Query<UiRegistry>();
  auto *graphics = app.Query<GraphicsServices>();
  const auto *theme = app.Query<ThemeService>();
  const auto *fonts = app.Query<EditorFonts>();
  if (!commands || !panels || !graphics || !theme || !fonts) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument,
              "editor.profiler needs editor.core and the host's services on the App"});
  }
  // Nothing of another owner may be taken away if a name is in use.
  if (panels->FindPanel(kPanel) != nullptr ||
      std::ranges::any_of(kCommands, [&](const char *id) { return commands->Find(id); })) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "the profiler's panel or commands already exist"});
  }
  MOSAIC_TRY_ASSIGN(ProfilerPanel *const panel,
                    app.EmplaceResource<ProfilerPanel>(*graphics, *theme, *fonts, app));
  const auto added = [&]() -> VoidResult {
    MOSAIC_TRY(panels->AddPanel({.id = kPanel,
                                 .title = "Profiler",
                                 .icon = ICON_LC_CHART_NO_AXES_COLUMN,
                                 .area = PanelArea::Right,
                                 .draw = [panel](UiFrame &) { panel->Draw(); }}));
    // An overlay is drawn in every frame, also while the panel is not.
    MOSAIC_TRY(
        panels->AddOverlay({.id = kRecorder, .draw = [panel](UiFrame &) { panel->Record(); }}));
    MOSAIC_TRY(app.MainSchedule().AddSystem(kStage, kSystem, [panel](App &) -> VoidResult {
      panel->ReadGraph();
      return {};
    }));
    return AddCommands(*commands);
  }();
  if (!added) {
    (void)Deactivate(app);
  }
  return added;
}

} // namespace

ModuleDesc EditorProfilerModule() {
  return {.id = "editor.profiler",
          .version = {0, 1, 0},
          .host_api = HostApiRange(),
          .deps = {{.id = "editor.core"}},
          .activate = &Activate,
          .deactivate = &Deactivate};
}

} // namespace mosaic::editor
