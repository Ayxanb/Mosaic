// A program to look at, not a CTest test: the editor with the theme studio open. Takes the options
// of mosaic_editor. The environment variable STUDIO_CHECK_SCENE picks what is shown:
//   open (default)   the studio as it opens
//   drag             a script that drags a dot of the gradient; prints whether it did what it
//   should bottom           the end of the values, with a text color that is hard to read look a
//   theme that is changed all over, with the studio closed

#include <array>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>

#include <imgui.h>
#include <imgui_internal.h>

#include <mosaic/app/app.hpp>

#include "host/editor_host.hpp"
#include "host/ui_frame.hpp"
#include "host/ui_registry.hpp"
#include "modules/editor_core/command_registry.hpp"
#include "modules/editor_core/editor_core_module.hpp"
#include "modules/editor_inspector/inspector_module.hpp"
#include "modules/editor_outliner/outliner_module.hpp"
#include "modules/editor_theme_studio/theme_studio.hpp"
#include "modules/editor_theme_studio/theme_studio_module.hpp"
#include "modules/editor_viewport/viewport_module.hpp"
#include "scripted_input.hpp"

namespace {

using namespace mosaic;
using namespace mosaic::editor;

struct Check {
  App *app = nullptr;
  std::string scene{};
  u32 frame = 0u;
  ImVec2 dot{};
  ThemeGradient before{};

  void Expect(bool right, const char *what) const {
    std::printf("%s: %s\n", right ? "right" : "WRONG", what);
  }
  [[nodiscard]] static ImGuiWindow *Find(std::string_view part) {
    for (ImGuiWindow *window : ImGui::GetCurrentContext()->Windows) {
      if (std::string_view(window->Name).find(part) != std::string_view::npos && window->Active) {
        return window;
      }
    }
    return nullptr;
  }
  static void Mouse(ImVec2 to) {
    test::Script([&] { ImGui::GetIO().AddMousePosEvent(to.x, to.y); });
  }
  static void Button(bool down) {
    test::Script([&] { ImGui::GetIO().AddMouseButtonEvent(0, down); });
  }

  void Drag(const ThemeStudio &studio) {
    const f32 scale = ImGui::GetStyle().FontScaleMain;
    const ImGuiWindow *const values = Find("/values_");
    if (values == nullptr) {
      return;
    }
    if (frame == 40u) {
      before = studio.Tokens().backdrop.gradient;
      // The heading above the field is a line with its gaps.
      const ImVec2 field(values->Pos.x,
                         values->Pos.y + (4.0f + 5.0f + 5.0f) * scale + ImGui::GetTextLineHeight());
      const f32 radius = 8.0f * scale;
      const glm::vec2 at = ToField(before.stops[0]).position;
      dot = {field.x + radius + at.x * (values->ContentRegionRect.GetWidth() - 2.0f * radius),
             field.y + radius + at.y * (132.0f * scale - 2.0f * radius)};
      Mouse(dot);
    } else if (frame == 43u) {
      Button(true);
    } else if (frame >= 46u && frame <= 56u) {
      const f32 part = static_cast<f32>(frame - 46u) / 10.0f;
      Mouse({dot.x - 80.0f * scale * part, dot.y - 60.0f * scale * part});
    } else if (frame == 59u) {
      Button(false);
    } else if (frame == 64u) {
      const ThemeTokens &now = studio.Tokens();
      Expect(studio.IsDirty(), "a drag changes the theme");
      Expect(now.backdrop.gradient.stops[0] != before.stops[0], "the dragged stop moved");
      Expect(now.backdrop.gradient.stops[1] == before.stops[1] &&
                 now.backdrop.gradient.stops[2] == before.stops[2],
             "the others did not");
      Expect(std::abs(ToField(now.backdrop.gradient.stops[0]).brightness -
                      ToField(before.stops[0]).brightness) < 0.01f,
             "its brightness stayed");
      Expect(!now.backdrop.workspace_gradients, "the workspaces give way to it");
      Expect(app->Query<ThemeService>()->Target().backdrop.gradient == now.backdrop.gradient,
             "the editor shows it");
      Expect(now.name == "My Twilight", "it is another theme now");
    }
  }

  void Drive() {
    ++frame;
    auto &studio = *app->Query<ThemeStudio>();
    if (frame == 3u) {
      test::ShieldInput();
      if (scene != "look") {
        (void)app->Query<CommandRegistry>()->Run(*app, "theme.studio");
      }
    }
    if (scene == "drag") {
      Drag(studio);
    } else if (scene == "bottom" && frame == 20u) {
      ThemeTokens tokens = studio.Tokens();
      tokens.colors.text_muted = {0.35f, 0.36f, 0.42f, 1.0f};
      studio.Edit(tokens);
    } else if (scene == "bottom" && frame > 20u) {
      if (ImGuiWindow *const values = Find("/values_")) {
        ImGui::SetScrollY(values, 1.0e6f);
      }
    } else if (scene == "look" && frame == 20u) {
      ThemeTokens tokens = studio.Tokens();
      tokens.backdrop.workspace_gradients = false;
      tokens.backdrop.gradient = {.stops = {{{0.24f, 0.09f, 0.16f, 1.0f},
                                             {0.10f, 0.12f, 0.24f, 1.0f},
                                             {0.05f, 0.20f, 0.20f, 1.0f}}},
                                  .count = 3u};
      tokens.geometry.content_gap_px = 16.0f;
      tokens.geometry.viewport_rounding_px = 24.0f;
      tokens.geometry.panel_rounding_px = 20.0f;
      tokens.colors.accent = {1.0f, 0.55f, 0.45f, 1.0f};
      studio.Edit(tokens);
    }
  }
};

VoidResult Activate(App &app) {
  MOSAIC_TRY_ASSIGN(Check * check, app.EmplaceResource<Check>());
  check->app = &app;
  const char *scene = std::getenv("STUDIO_CHECK_SCENE");
  check->scene = scene != nullptr ? scene : "open";
  return app.Query<UiRegistry>()->AddOverlay(
      {.id = "check", .order = 100, .draw = [check](UiFrame &) { check->Drive(); }});
}

VoidResult Deactivate(App &app) {
  app.Query<UiRegistry>()->RemoveOverlay("check");
  app.RemoveResource<Check>();
  return {};
}

} // namespace

int main(int argc, char **argv) {
  const std::array modules{
      EditorCoreModule(),
      EditorViewportModule(),
      EditorOutlinerModule(),
      EditorInspectorModule(),
      EditorThemeStudioModule(),
      ModuleDesc{.id = "check.theme_studio",
                 .version = {0, 1, 0},
                 .host_api = HostApiRange(),
                 .deps = {{.id = "editor.viewport"}, {.id = "editor.theme_studio"}},
                 .activate = &Activate,
                 .deactivate = &Deactivate}};
  return RunEditor(argc, argv, modules);
}
