#include "modules/editor_shell/shell_widgets.hpp"

#include <cmath>
#include <format>

#include <mosaic/app/app.hpp>

#include "host/ui_registry.hpp"
#include "modules/editor_core/command_registry.hpp"
#include "modules/editor_core/notifications.hpp"
#include "modules/editor_theme/imgui_style.hpp"
#include "modules/editor_theme/ui_motion.hpp"

namespace mosaic::editor {

namespace {

constexpr ImGuiWindowFlags kBareWindow =
    ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoDocking |
    ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove |
    ImGuiWindowFlags_NoFocusOnAppearing;

} // namespace

void BeginBare(const char *name, ImVec2 pos, ImVec2 size, ImVec2 padding, ImGuiWindowFlags flags) {
  ImGui::SetNextWindowPos(pos);
  ImGui::SetNextWindowSize(size);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, padding);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(1.0f, 1.0f));
  ImGui::Begin(name, nullptr, kBareWindow | flags);
  ImGui::PopStyleVar(3);
}

void RunCommand(const ShellContext &context, std::string_view id) {
  if (!context.commands.IsEnabled(context.app, id))
    return;
  // Copied first: the command may remove itself.
  const std::string key = std::format("command.{}", id);
  const std::string title = context.commands.Find(id)->title;
  if (const VoidResult run = context.commands.Run(context.app, id); !run)
    context.notices.Post(key, NoticeLevel::Error, std::format("{} failed", title),
                         run.error().message);
}

std::string ShortcutText(const CommandDesc *command) {
  return command != nullptr && command->shortcut ? FormatKeyChord(*command->shortcut)
                                                 : std::string();
}

std::string PanelLabel(const PanelDesc &panel) {
  return panel.icon.empty() ? panel.title : std::format("{}  {}", panel.icon, panel.title);
}

ImU32 Color(const glm::vec4 &color, f32 alpha) {
  return ImGui::GetColorU32(ImVec4(color.r, color.g, color.b, color.a * alpha));
}

void CenteredText(ImDrawList &draw_list, ImVec2 min, ImVec2 max, ImU32 color,
                  std::string_view text) {
  const char *end = text.data() + text.size();
  const ImVec2 size = ImGui::CalcTextSize(text.data(), end);
  // Whole pixels keep glyphs sharp.
  const ImVec2 at(std::floor((min.x + max.x - size.x) * 0.5f),
                  std::floor((min.y + max.y - size.y) * 0.5f));
  draw_list.AddText(at, color, text.data(), end);
}

bool IconButton(const ShellContext &context, const char *id, const char *icon, ImVec2 size,
                ButtonLook look) {
  const bool pressed = ImGui::InvisibleButton(id, size);
  const ImGuiID item_id = ImGui::GetItemID();
  const bool hovered = ImGui::IsItemHovered();
  const bool held = ImGui::IsItemActive();
  const ImVec2 min = ImGui::GetItemRectMin();
  const ImVec2 max = ImGui::GetItemRectMax();
  const ThemeTokens::Colors &colors = context.theme.colors;
  ImDrawList &draw_list = *ImGui::GetWindowDrawList();
  const f32 rounding = ImGui::GetStyle().FrameRounding;

  const f32 hover_t = AnimFloat(item_id ^ 0x9e3779b9u, hovered ? 1.0f : 0.0f, kHoverSpeed);
  const f32 press_t =
      AnimFloat(item_id ^ 0x85ebca6bu, (hovered && held) ? 1.0f : 0.0f, kPressSpeed);
  const f32 on_t = AnimFloat(item_id ^ 0xc2b2ae35u, look.on ? 1.0f : 0.0f, kSelectSpeed);

  if (look.filled && on_t < 0.99f) {
    draw_list.AddRectFilled(
        min, max, MultiplyAlpha(ImGui::GetColorU32(ImGuiCol_Button), 1.0f - on_t), rounding);
  }
  if (on_t > 0.01f) {
    draw_list.AddRectFilled(
        min, max, MultiplyAlpha(ImGui::GetColorU32(ImGuiCol_FrameBgActive), on_t), rounding);
  }
  if (hover_t > 0.01f) {
    const ImVec4 hover_col = LerpColor(ImGui::GetStyleColorVec4(ImGuiCol_ButtonHovered),
                                       ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive), press_t);
    draw_list.AddRectFilled(
        min, max, MultiplyAlpha(ImGui::ColorConvertFloat4ToU32(hover_col), hover_t), rounding);
  }
  if (on_t > 0.01f) {
    draw_list.AddRect(min, max, WithAlphaU32(colors.accent, 0.38f * on_t), rounding);
  }
  const f32 quiet_t = AnimFloat(item_id ^ 0x27d4eb2fu, look.quiet ? 1.0f : 0.0f, kSelectSpeed);
  const ImVec4 rest = LerpColor(colors.text_primary, colors.text_muted, quiet_t * (1.0f - hover_t));
  const ImVec4 ink = LerpColor(rest, ToImVec4(colors.accent), on_t);
  CenteredText(draw_list, min, max, ImGui::ColorConvertFloat4ToU32(ink), icon);
  return pressed;
}

} // namespace mosaic::editor
