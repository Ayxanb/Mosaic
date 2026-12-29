#include "modules/editor_shell/status_bar.hpp"

#include <cmath>
#include <format>
#include <string>

#include <IconsLucide.h>
#include <imgui.h>

#include "host/editor_services.hpp"
#include "modules/editor_core/log_store.hpp"
#include "modules/editor_core/scene_document.hpp"
#include "modules/editor_core/selection.hpp"
#include "modules/editor_theme/ui_motion.hpp"

namespace mosaic::editor {

namespace {

[[nodiscard]] f32 TextWidth(std::string_view text) noexcept {
  return ImGui::CalcTextSize(text.data(), text.data() + text.size()).x;
}

void DrawSeparatorLine(ImDrawList &draw_list, f32 x, f32 y0, f32 y1, ImU32 color) {
  draw_list.AddLine(ImVec2(x, y0), ImVec2(x, y1), color, 1.0f);
}

} // namespace

StatusBarActions DrawStatusBar(const ShellContext &context, const SceneDocument &scene,
                               const SelectionService &selection, bool show_times,
                               const LogStore *logs, const GraphicsServices *graphics) {
  StatusBarActions actions;
  const ImVec2 display = ImGui::GetMainViewport()->Size;
  const f32 height = std::round(context.Px(kStatusBarHeight));
  const f32 top = display.y - height;
  if (display.x < 1.0f || height < 1.0f) {
    return actions;
  }

  ImGui::SetNextWindowPos(ImVec2(0.0f, top));
  ImGui::SetNextWindowSize(ImVec2(display.x, height));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(1.0f, 1.0f));
  ImGui::Begin("##shell_status", nullptr,
               ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground |
                   ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings |
                   ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoBringToFrontOnFocus |
                   ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing);
  ImGui::PopStyleVar(3);

  const ThemeTokens &theme = context.theme;
  ImDrawList &draw_list = *ImGui::GetWindowDrawList();
  draw_list.AddRectFilled(ImVec2(0.0f, top), ImVec2(display.x, display.y),
                          Color(theme.glass_overlays.surface));
  draw_list.AddLine(ImVec2(0.0f, top), ImVec2(display.x, top), Color(theme.glass_overlays.border),
                    1.0f);

  const f32 pad = context.Px(10.0f);
  const f32 sep_gap = context.Px(8.0f);
  const f32 text_y = std::floor(top + (height - ImGui::GetFontSize()) * 0.5f);
  const f32 sep_y0 = top + context.Px(5.0f);
  const f32 sep_y1 = display.y - context.Px(5.0f);
  const ImU32 sep_color = Color(theme.glass_overlays.border);
  const ImU32 muted = Color(theme.colors.text_muted);

  f32 x = pad;
  const auto draw_text = [&](std::string_view text, ImU32 color) {
    draw_list.AddText(ImVec2(x, text_y), color, text.data(), text.data() + text.size());
    x += TextWidth(text);
  };
  const auto sep = [&]() {
    x += sep_gap;
    DrawSeparatorLine(draw_list, x, sep_y0, sep_y1, sep_color);
    x += sep_gap;
  };

  const PlayMode play = scene.Play();
  const f32 dot_r = context.Px(3.0f);
  const f32 dot_cy = std::floor(top + height * 0.5f);
  if (play == PlayMode::Playing) {
    const f32 pulse = 0.65f + 0.35f * std::sin(static_cast<f32>(ImGui::GetTime()) * 4.5f);
    draw_list.AddCircleFilled(ImVec2(x + dot_r, dot_cy), dot_r,
                              WithAlphaU32(theme.colors.success, pulse));
    x += dot_r * 2.0f + context.Px(6.0f);
    draw_text(ICON_LC_PLAY " Playing", Color(theme.colors.success));
  } else if (play == PlayMode::Paused) {
    draw_list.AddCircleFilled(ImVec2(x + dot_r, dot_cy), dot_r, Color(theme.colors.warning));
    x += dot_r * 2.0f + context.Px(6.0f);
    draw_text(ICON_LC_PAUSE " Paused", Color(theme.colors.warning));
  }
  if (const size_t selected = selection.Ids().size(); selected > 0u) {
    if (play != PlayMode::Editing)
      sep();
    draw_text(std::format("{} selected", selected), muted);
  }

  // On the right the frame time, when it matters, and what the console has to tell.
  f32 rx = display.x - pad;
  if (show_times && graphics != nullptr && graphics->times.frame_ms > 0.0f) {
    const f32 fps = 1000.0f / graphics->times.frame_ms;
    const std::string perf = std::format("{:.1f} ms ({:.0f} fps)", graphics->times.frame_ms, fps);
    rx -= TextWidth(perf);
    draw_list.AddText(ImVec2(rx, text_y), muted, perf.data(), perf.data() + perf.size());
    rx -= 2.0f * sep_gap;
  }

  const u32 warnings = logs != nullptr ? logs->WarnCount() : 0u;
  const u32 errors = logs != nullptr ? logs->ErrorCount() : 0u;
  if (warnings + errors > 0u) {
    const f32 inner = context.Px(4.0f);
    const std::string warn_text =
        warnings > 0u ? std::format(ICON_LC_TRIANGLE_ALERT " {}", warnings) : std::string();
    const std::string err_text =
        errors > 0u ? std::format(ICON_LC_CIRCLE_X " {}", errors) : std::string();
    const f32 gap = warnings > 0u && errors > 0u ? context.Px(10.0f) : 0.0f;
    const f32 btn_w = TextWidth(warn_text) + gap + TextWidth(err_text) + 2.0f * inner;
    const ImVec2 btn_min(rx - btn_w, top + context.Px(2.0f));
    const ImVec2 btn_max(rx, display.y - context.Px(2.0f));
    ImGui::SetCursorScreenPos(btn_min);
    if (ImGui::InvisibleButton("##status_console", ImVec2(btn_w, btn_max.y - btn_min.y))) {
      actions.toggle_console = true;
    }
    const f32 hover_t = AnimFloat(ImGui::GetItemID() ^ 0x9e3779b9u,
                                  ImGui::IsItemHovered() ? 1.0f : 0.0f, kHoverSpeed);
    if (hover_t > 0.01f) {
      draw_list.AddRectFilled(btn_min, btn_max,
                              MultiplyAlpha(ImGui::GetColorU32(ImGuiCol_ButtonHovered), hover_t),
                              ImGui::GetStyle().FrameRounding);
    }
    ImGui::SetItemTooltip("Toggle Console");
    x = btn_min.x + inner;
    draw_text(warn_text, Color(theme.colors.warning));
    x += gap;
    draw_text(err_text, Color(theme.colors.danger));
  }

  ImGui::End();
  return actions;
}

} // namespace mosaic::editor
