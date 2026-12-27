#include "modules/editor_shell/sidebar.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <string>
#include <vector>

#include <IconsLucide.h>

#include "host/ui_frame.hpp"
#include "host/ui_registry.hpp"
#include "modules/editor_core/command_registry.hpp"
#include "modules/editor_theme/ui_motion.hpp"

namespace mosaic::editor {

namespace {

constexpr f32 kButtonHeight = 34.0f;
constexpr f32 kButtonSpacing = 6.0f;
constexpr f32 kPanelTitleHeight = 28.0f;
constexpr f32 kPanelTitleSize = 0.9f; // of the base font size

struct Action {
  const char *command;
  const char *title; ///< For a command that does not exist yet.
  const char *icon;
};

constexpr std::array<Action, 4> kActions = {
    Action{"play.toggle", "Play", ICON_LC_PLAY},
    Action{"gizmo.cycle", "Gizmo mode", ICON_LC_MOVE_3D},
    Action{"snap.toggle", "Snapping", ICON_LC_MAGNET},
    Action{"palette.open", "Command palette", ICON_LC_SEARCH},
};

void ActionButton(const ShellContext &context, const Action &action, ImVec2 size) {
  const CommandDesc *command = context.commands.Find(action.command);
  const bool enabled =
      command != nullptr && context.commands.IsEnabled(context.app, action.command);
  const bool on = command != nullptr && command->checked && command->checked(context.app);
  const char *icon =
      command != nullptr && !command->icon.empty() ? command->icon.c_str() : action.icon;
  std::string tip = command != nullptr ? command->title : std::string(action.title);
  if (const std::string shortcut = ShortcutText(command); !shortcut.empty())
    tip += "  " + shortcut;

  ImGui::BeginDisabled(!enabled);
  const bool pressed = IconButton(context, action.command, icon, size, {.on = on, .filled = true});
  ImGui::EndDisabled();
  ImGui::SetItemTooltip("%s", tip.c_str());
  if (pressed)
    RunCommand(context, action.command);
}

void WorkspaceButton(const ShellContext &context, const SidebarModel &model,
                     const Workspace &workspace, ImVec2 size) {
  const std::string command = "workspace." + workspace.id;
  std::string tip = workspace.name;
  if (const std::string shortcut = ShortcutText(context.commands.Find(command)); !shortcut.empty())
    tip += "  " + shortcut;
  const bool active = &workspace == model.active;
  if (IconButton(context, command.c_str(), workspace.icon.c_str(), size, {.on = active}))
    RunCommand(context, command);
  const ImGuiID item_id = ImGui::GetItemID();
  ImGui::SetItemTooltip("%s", tip.c_str());
  const f32 bar_t = AnimFloat(item_id ^ 0x517cc1b7u, active ? 1.0f : 0.0f, kSelectSpeed);
  if (bar_t > 0.01f) {
    // A short bar under the icon marks the active workspace.
    const f32 eased = EaseOutCubic(bar_t);
    const ImVec2 min = ImGui::GetItemRectMin();
    const ImVec2 max = ImGui::GetItemRectMax();
    const f32 half = context.Px(7.0f) * eased;
    const f32 center = std::floor((min.x + max.x) * 0.5f);
    ImGui::GetWindowDrawList()->AddRectFilled(
        ImVec2(center - half, max.y - context.Px(3.0f)), ImVec2(center + half, max.y),
        WithAlphaU32(context.theme.colors.accent, context.theme.colors.accent.a * eased),
        context.Px(1.5f));
  }
}

void DrawPanel(const ShellContext &context, UiFrame &ui, const PanelDesc &panel, ImVec2 origin,
               ImVec2 size, bool card_fill, std::unordered_map<std::string, CompactEdge> *compact) {
  const ThemeTokens &theme = context.theme;
  ImDrawList &draw_list = *ImGui::GetWindowDrawList();
  const f32 rounding = context.Px(theme.geometry.panel_rounding_px);
  const ImVec2 max(origin.x + size.x, origin.y + size.y);
  if (card_fill)
    draw_list.AddRectFilled(origin, max, Color(theme.glass_overlays.surface), rounding);
  draw_list.AddRect(origin, max, Color(theme.glass_overlays.border), rounding);

  const f32 title_height = context.Px(kPanelTitleHeight);
  f32 hdr_hover = 0.0f;
  if (compact != nullptr && size.x > 1.0f && title_height > 1.0f) {
    ImGui::SetCursorScreenPos(origin);
    ImGui::InvisibleButton(("##sb_hdr_" + panel.id).c_str(), ImVec2(size.x, title_height));
    hdr_hover = AnimFloat(ImGui::GetItemID() ^ 0x9e3779b9u, ImGui::IsItemHovered() ? 1.0f : 0.0f,
                          kHoverSpeed);
    if (ImGui::BeginPopupContextItem(("##sb_ctx_" + panel.id).c_str())) {
      if (ImGui::MenuItem("Compact to Right Edge")) {
        (*compact)[panel.id] = CompactEdge::Right;
      }
      if (ImGui::MenuItem("Compact to Bottom Edge")) {
        (*compact)[panel.id] = CompactEdge::Bottom;
      }
      ImGui::EndPopup();
    }
  }
  if (hdr_hover > 0.01f) {
    draw_list.AddRectFilled(origin, ImVec2(max.x, origin.y + title_height),
                            ImGui::ColorConvertFloat4ToU32(VeilColor(theme, 0.05f * hdr_hover)),
                            rounding, ImDrawFlags_RoundCornersTop);
  }
  const f32 divider_y = std::floor(origin.y + title_height) + 0.5f;
  draw_list.AddLine(ImVec2(origin.x + 1.0f, divider_y), ImVec2(max.x - 1.0f, divider_y),
                    ImGui::ColorConvertFloat4ToU32(
                        VeilColor(theme, theme.polarity == ThemePolarity::Dark ? 0.07f : 0.09f)),
                    1.0f);

  ImGui::PushFont(nullptr, theme.typography.base_size_px * kPanelTitleSize);
  const std::string title =
      panel.icon.empty() ? panel.title : std::format("{}  {}", panel.icon, panel.title);
  draw_list.PushClipRect(origin, max, true);
  const ImVec4 title_col =
      LerpColor(theme.colors.text_muted, theme.colors.text_primary, hdr_hover * 0.55f);
  draw_list.AddText(ImVec2(origin.x + ImGui::GetStyle().WindowPadding.x,
                           std::floor(origin.y + (title_height - ImGui::GetFontSize()) * 0.5f)),
                    ImGui::ColorConvertFloat4ToU32(title_col), title.c_str());
  draw_list.PopClipRect();
  ImGui::PopFont();

  const ImVec2 body(size.x, size.y - title_height);
  if (body.y < 1.0f)
    return;
  ImGui::SetCursorScreenPos(ImVec2(origin.x, origin.y + title_height));
  ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
  if (panel.full_bleed)
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
  const bool visible = ImGui::BeginChild(("##sidebar_" + panel.id).c_str(), body,
                                         ImGuiChildFlags_AlwaysUseWindowPadding);
  if (panel.full_bleed)
    ImGui::PopStyleVar();
  ImGui::PopStyleColor();
  if (visible)
    panel.draw(ui);
  ImGui::EndChild();
}

} // namespace

void DrawExpandedSidebar(const ShellContext &context, UiFrame &ui, const SidebarModel &model,
                         ImVec2 origin, ImVec2 size, bool card_fill) {
  const f32 spacing = context.Px(kButtonSpacing);
  const f32 gap = context.Px(context.theme.geometry.content_gap_px);
  const f32 row = context.Px(kButtonHeight);

  const f32 action_width =
      std::floor((size.x - spacing * (kActions.size() - 1u)) / kActions.size());
  for (size_t i = 0u; i < kActions.size(); ++i) {
    ImGui::SetCursorScreenPos(
        ImVec2(origin.x + static_cast<f32>(i) * (action_width + spacing), origin.y));
    // The last one takes what rounding left over.
    const f32 width = i + 1u < kActions.size()
                          ? action_width
                          : size.x - static_cast<f32>(i) * (action_width + spacing);
    ActionButton(context, kActions[i], ImVec2(width, row));
  }

  const f32 count = static_cast<f32>(model.workspaces.size());
  const f32 slot = std::floor((size.x - spacing * (count - 1.0f)) / count);
  f32 x = origin.x + std::floor((size.x - count * slot - (count - 1.0f) * spacing) * 0.5f);
  const f32 workspaces_y = origin.y + size.y - row;
  for (const Workspace &workspace : model.workspaces) {
    ImGui::SetCursorScreenPos(ImVec2(x, workspaces_y));
    WorkspaceButton(context, model, workspace, ImVec2(slot, row));
    x += slot + spacing;
  }

  std::vector<const PanelDesc *> panels;
  for (const std::string &id : model.active->sidebar_panels) {
    if (model.compact != nullptr && model.compact->contains(id))
      continue;
    if (const PanelDesc *panel = context.panels.FindPanel(id))
      panels.push_back(panel);
  }
  if (panels.empty())
    return;
  const f32 top = origin.y + row + gap;
  const f32 bottom = workspaces_y - gap;
  const f32 parts = static_cast<f32>(panels.size());
  const f32 height = std::floor((bottom - top - gap * (parts - 1.0f)) / parts);
  if (height <= 0.0f)
    return;
  for (size_t i = 0u; i < panels.size(); ++i) {
    const f32 y = top + static_cast<f32>(i) * (height + gap);
    const f32 last = i + 1u < panels.size() ? height : bottom - y;
    DrawPanel(context, ui, *panels[i], ImVec2(origin.x, y), ImVec2(size.x, last), card_fill,
              model.compact);
  }
}

void DrawRailSidebar(const ShellContext &context, const SidebarModel &model, ImVec2 origin,
                     ImVec2 size) {
  const f32 spacing = context.Px(kButtonSpacing);
  const ImVec2 button(size.x, context.Px(kButtonHeight));
  f32 y = origin.y;
  for (const Action &action : kActions) {
    ImGui::SetCursorScreenPos(ImVec2(origin.x, y));
    ActionButton(context, action, button);
    y += button.y + spacing;
  }

  const f32 count = static_cast<f32>(model.workspaces.size());
  // At the bottom, and below the actions when the window is too low for both.
  f32 at = std::max(y, origin.y + size.y - count * button.y - (count - 1.0f) * spacing);
  for (const Workspace &workspace : model.workspaces) {
    ImGui::SetCursorScreenPos(ImVec2(origin.x, at));
    WorkspaceButton(context, model, workspace, button);
    at += button.y + spacing;
  }
}

} // namespace mosaic::editor
