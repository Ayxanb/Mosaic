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
                               const SelectionService &selection, std::string_view workspace_name,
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
  } else {
    draw_list.AddCircleFilled(ImVec2(x + dot_r, dot_cy), dot_r,
                              WithAlphaU32(theme.colors.text_muted, 0.5f));
    x += dot_r * 2.0f + context.Px(6.0f);
    draw_text("Editing", muted);
  }
  sep();
  const std::string sel_text = std::format("{} selected", selection.Ids().size());
  draw_text(sel_text, muted);
  if (!workspace_name.empty()) {
    sep();
    draw_text(workspace_name, muted);
  }

  // Right side: frame time/FPS and clickable console counts.
  f32 rx = display.x - pad;
  if (graphics != nullptr && graphics->times.frame_ms > 0.0f) {
    const f32 fps = 1000.0f / graphics->times.frame_ms;
    const std::string perf = std::format("{:.1f} ms ({:.0f} fps)", graphics->times.frame_ms, fps);
    rx -= TextWidth(perf);
    draw_list.AddText(ImVec2(rx, text_y), muted, perf.data(), perf.data() + perf.size());
    rx -= sep_gap;
    DrawSeparatorLine(draw_list, rx, sep_y0, sep_y1, sep_color);
    rx -= sep_gap;
  }

  if (logs != nullptr) {
    const u32 warns = logs->WarnCount();
    const u32 errors = logs->ErrorCount();
    const std::string warn_text = std::format(ICON_LC_TRIANGLE_ALERT " {}", warns);
    const std::string err_text = std::format(ICON_LC_CIRCLE_X " {}", errors);
    const f32 gap = context.Px(10.0f);
    const f32 btn_w = TextWidth(warn_text) + gap + TextWidth(err_text) + context.Px(8.0f);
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

    f32 cx = btn_min.x + context.Px(4.0f);
    draw_list.AddText(ImVec2(cx, text_y), warns > 0u ? Color(theme.colors.warning) : muted,
                      warn_text.data(), warn_text.data() + warn_text.size());
    cx += TextWidth(warn_text) + gap;
    draw_list.AddText(ImVec2(cx, text_y), errors > 0u ? Color(theme.colors.danger) : muted,
                      err_text.data(), err_text.data() + err_text.size());
  }

  ImGui::End();
  return actions;
}

} // namespace mosaic::editor
