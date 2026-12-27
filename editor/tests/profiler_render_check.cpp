// A program to look at, not a CTest test: the editor with the profiler beside a viewport. Takes the
// options of mosaic_editor. The environment variable PROFILER_CHECK_SCENE picks the state:
//   live (default)   some seconds of frames
//   pointed          the mouse in the chart of the passes: all charts show that frame
//   target           the mouse on the life of a transient target
//   narrow           the panel in the sidebar's place, at a narrow width
//   paused           paused for the second half of the run: must not move
// Prints how long recording takes with the passes of this editor.

#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>

#include <imgui.h>
#include <imgui_internal.h>

#include <mosaic/app/app.hpp>

#include "host/editor_host.hpp"
#include "host/editor_services.hpp"
#include "host/ui_frame.hpp"
#include "host/ui_registry.hpp"
#include "modules/editor_core/command_registry.hpp"
#include "modules/editor_core/editor_core_module.hpp"
#include "modules/editor_profiler/frame_history.hpp"
#include "modules/editor_profiler/profiler_module.hpp"
#include "modules/editor_profiler/profiler_panel.hpp"
#include "modules/editor_viewport/viewport_module.hpp"
#include "scripted_input.hpp"

namespace {

using namespace mosaic;
using namespace mosaic::editor;
using Clock = std::chrono::steady_clock;

struct Check {
  std::string scene{};
  App *app = nullptr;
  u32 frame = 0u;
  FrameHistory measured{};
  Clock::duration spent{};
  u32 paused_at = 0u;

  void Point(f32 x, f32 y) const {
    test::Script([&] { ImGui::GetIO().AddMousePosEvent(x, y); });
  }

  void Drive() {
    ++frame;
    if (frame == 3u) {
      test::ShieldInput();
      (void)app->Query<CommandRegistry>()->Run(*app, "workspace.profile");
    }
    const auto &services = *app->Query<GraphicsServices>();
    const Clock::time_point start = Clock::now();
    measured.Record(services.times.frame_ms, services.times.cpu_ms,
                    services.render.LastGpuTimings());
    spent += Clock::now() - start;

    ImGuiWindow *panel = nullptr;
    for (ImGuiWindow *window : ImGui::GetCurrentContext()->Windows) {
      if (std::string_view(window->Name).ends_with("###profiler")) {
        panel = window;
      }
    }
    const f32 scale = ImGui::GetStyle().FontScaleMain;
    if (panel != nullptr && frame > 60u) {
      if (scene == "pointed") {
        Point(panel->Pos.x + panel->Size.x * 0.4f, panel->Pos.y + 480.0f * scale);
      } else if (scene == "target") {
        ImGui::SetScrollY(panel, 1.0e6f);
        Point(panel->Pos.x + 346.0f * scale, panel->Pos.y + 0.7f * panel->Size.y);
      }
    }
    if (scene == "paused" && frame == 100u) {
      (void)app->Query<CommandRegistry>()->Run(*app, "profiler.pause");
      paused_at = app->Query<ProfilerPanel>()->History().Size();
    }
  }
};

VoidResult Activate(App &app) {
  MOSAIC_TRY_ASSIGN(Check * check, app.EmplaceResource<Check>());
  check->app = &app;
  const char *scene = std::getenv("PROFILER_CHECK_SCENE");
  check->scene = scene != nullptr ? scene : "live";
  if (check->scene != "narrow") {
    return app.Query<UiRegistry>()->AddOverlay(
        {.id = "check", .order = 100, .draw = [check](UiFrame &) { check->Drive(); }});
  }
  return app.Query<UiRegistry>()->AddOverlay(
      {.id = "check", .order = 100, .draw = [check](UiFrame &) {
         check->Drive();
         const f32 scale = ImGui::GetStyle().FontScaleMain;
         ImGui::SetNextWindowPos({20.0f * scale, 60.0f * scale});
         ImGui::SetNextWindowSize({330.0f * scale, 800.0f * scale});
         ImGui::SetNextWindowBgAlpha(1.0f);
         ImGui::Begin("Narrow", nullptr,
                      ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                          ImGuiWindowFlags_NoDocking);
         check->app->Query<ProfilerPanel>()->Draw();
         ImGui::End();
       }});
}

VoidResult Deactivate(App &app) {
  const Check &check = *app.Query<Check>();
  const FrameHistory &history = check.measured;
  u32 passes = 0u;
  for (u32 slot = 0u; slot < FrameHistory::kPasses; ++slot) {
    passes += history.HasPass(slot) ? 1u : 0u;
  }
  std::printf("recording takes %.4f ms per frame with %u passes, over %u frames\n",
              std::chrono::duration<f64, std::milli>(check.spent).count() / check.frame, passes,
              check.frame);
  if (check.scene == "paused") {
    std::printf("held frames when paused: %u, at the end: %u\n", check.paused_at,
                app.Query<ProfilerPanel>()->History().Size());
  }
  app.Query<UiRegistry>()->RemoveOverlay("check");
  app.RemoveResource<Check>();
  return {};
}

} // namespace

int main(int argc, char **argv) {
  const std::array modules{
      EditorCoreModule(), EditorViewportModule(), EditorProfilerModule(),
      ModuleDesc{.id = "check.profiler",
                 .version = {0, 1, 0},
                 .host_api = HostApiRange(),
                 .deps = {{.id = "editor.viewport"}, {.id = "editor.profiler"}},
                 .activate = &Activate,
                 .deactivate = &Deactivate}};
  return RunEditor(argc, argv, modules);
}
