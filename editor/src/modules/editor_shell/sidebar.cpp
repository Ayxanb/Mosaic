#include "modules/editor_shell/sidebar.hpp"

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#include <IconsLucide.h>

#include "host/ui_frame.hpp"
#include "host/ui_registry.hpp"
#include "modules/editor_core/command_registry.hpp"
#include "modules/editor_theme/ui_motion.hpp"

namespace mosaic::editor {

namespace {

// Pixels at a UI scale of 1.
constexpr f32 kButtonSpacing = 4.0f;
constexpr f32 kPanelTitleHeight = 28.0f;
constexpr f32 kLowestPanel = 110.0f;

// Names the button drawn last, beside the rail, where it covers no other button.
void Tip(const ShellContext &context, const std::string &name, std::string_view command) {
  if (!ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
    return;
  const ImVec2 min = ImGui::GetItemRectMin();
  const ImVec2 max = ImGui::GetItemRectMax();
  ImGui::SetNextWindowPos(ImVec2(max.x + context.Px(10.0f), std::floor((min.y + max.y) * 0.5f)),
                          ImGuiCond_Always, ImVec2(0.0f, 0.5f));
  const std::string shortcut = ShortcutText(context.commands.Find(command));
  ImGui::SetTooltip("%s", (shortcut.empty() ? name : name + "  " + shortcut).c_str());
}

// Every panel that has a place in the workspace or was given one, and the console.
[[nodiscard]] std::vector<const PanelDesc *> RailPanels(const ShellContext &context,
                                                        const SidebarModel &model) {
  std::vector<const PanelDesc *> panels;
  const auto add = [&](std::string_view id) {
    const PanelDesc *const panel = context.panels.FindPanel(id);
    if (panel != nullptr && id != "viewport" && std::ranges::find(panels, panel) == panels.end())
      panels.push_back(panel);
  };
  const Workspace &workspace = *model.active;
  for (const std::vector<std::string> *ids : {&workspace.sidebar_panels, &workspace.center,
                                              &workspace.right.panels, &workspace.bottom.panels})
    std::ranges::for_each(*ids, add);
  std::ranges::for_each(model.own->opened, add);
  for (const auto &[id, edge] : model.own->auto_hide)
    add(id);
  add("console");
  return panels;
}

} // namespace

void DrawPanelCard(const ShellContext &context, UiFrame &ui, const PanelDesc &panel, ImVec2 origin,
                   ImVec2 size, bool card_fill, PanelLayout *layout) {
  const ThemeTokens &theme = context.theme;
  ImDrawList &draw_list = *ImGui::GetWindowDrawList();
  const f32 rounding = context.Px(theme.geometry.panel_rounding_px);
  const ImVec2 max(origin.x + size.x, origin.y + size.y);
  if (card_fill)
    draw_list.AddRectFilled(origin, max, Color(theme.glass_overlays.surface), rounding);
  draw_list.AddRect(origin, max, Color(theme.glass_overlays.border), rounding);

  const f32 title_height = context.Px(kPanelTitleHeight);
  f32 hdr_hover = 0.0f;
  if (layout != nullptr && size.x > 1.0f && title_height > 1.0f) {
    ImGui::SetCursorScreenPos(origin);
    ImGui::InvisibleButton(("##sb_hdr_" + panel.id).c_str(), ImVec2(size.x, title_height));
    hdr_hover = AnimFloat(ImGui::GetItemID() ^ 0x9e3779b9u, ImGui::IsItemHovered() ? 1.0f : 0.0f,
                          kHoverSpeed);
    if (ImGui::BeginPopupContextItem(("##sb_ctx_" + panel.id).c_str())) {
      if (ImGui::MenuItem("Auto-hide at the Right Edge"))
        layout->AutoHide(panel.id, Edge::Right);
      if (ImGui::MenuItem("Auto-hide at the Bottom Edge"))
        layout->AutoHide(panel.id, Edge::Bottom);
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

  const std::string title = PanelLabel(panel);
  draw_list.PushClipRect(origin, max, true);
  const ImVec4 title_col =
      LerpColor(theme.colors.text_muted, theme.colors.text_primary, 0.6f + hdr_hover * 0.4f);
  draw_list.AddText(ImVec2(origin.x + ImGui::GetStyle().WindowPadding.x,
                           std::floor(origin.y + (title_height - ImGui::GetFontSize()) * 0.5f)),
                    ImGui::ColorConvertFloat4ToU32(title_col), title.c_str());
  draw_list.PopClipRect();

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

void DrawSidebarPanels(const ShellContext &context, UiFrame &ui, const SidebarModel &model,
                       ImVec2 origin, ImVec2 size, bool card_fill) {
  std::vector<const PanelDesc *> panels;
  for (const std::string &id : model.active->sidebar_panels) {
    const PanelDesc *const panel = context.panels.FindPanel(id);
    if (panel != nullptr && model.shown->IsInSidebar(*model.active, id))
      panels.push_back(panel);
  }
  if (panels.empty() || size.x < 1.0f)
    return;
  const f32 gap = context.Px(context.theme.geometry.content_gap_px);
  const f32 parts = static_cast<f32>(panels.size());
  const f32 height = std::floor((size.y - gap * (parts - 1.0f)) / parts);
  if (height <= 0.0f)
    return;
  const f32 bottom = origin.y + size.y;
  const f32 lowest = context.Px(kLowestPanel);
  const bool divided = panels.size() == 2u && size.y - gap > 2.0f * lowest;
  f32 y = origin.y;
  for (size_t i = 0u; i < panels.size(); ++i) {
    f32 own = i + 1u < panels.size() ? height : bottom - y;
    if (divided && i == 0u && *model.lower_px > 0.0f)
      own = size.y - gap -
            std::round(std::clamp(context.Px(*model.lower_px), lowest, size.y - gap - lowest));
    DrawPanelCard(context, ui, *panels[i], ImVec2(origin.x, y), ImVec2(size.x, own), card_fill,
                  model.own);
    y += own + gap;
    if (divided && i == 0u)
      DrawResizeEdge(context,
                     {.id = "##sidebar_divider",
                      .edge = Edge::Bottom,
                      .min = ImVec2(origin.x, y - gap),
                      .size = ImVec2(size.x, std::max(gap, 4.0f)),
                      .free_edge = y,
                      .fixed_edge = bottom,
                      .smallest = lowest,
                      .largest = size.y - gap - lowest},
                     *model.lower_px, *model.divider);
  }
}

std::string DrawRail(const ShellContext &context, const SidebarModel &model, ImVec2 origin,
                     ImVec2 size) {
  const std::vector<const PanelDesc *> panels = RailPanels(context, model);
  const f32 count = static_cast<f32>(model.workspaces.size());
  // Lower buttons in a window that is too low for all of them.
  const f32 spacing = context.Px(kButtonSpacing);
  const f32 all = static_cast<f32>(panels.size()) + count;
  const f32 step = std::min(size.x + spacing, std::floor(size.y / std::max(all, 1.0f)));
  const ImVec2 button(size.x, std::max(step - spacing, 1.0f));
  std::string clicked;
  f32 y = origin.y;
  for (const PanelDesc *panel : panels) {
    const bool shown = model.is_visible(panel->id);
    ImGui::SetCursorScreenPos(ImVec2(origin.x, y));
    if (IconButton(context, ("##rail_" + panel->id).c_str(),
                   panel->icon.empty() ? ICON_LC_APP_WINDOW : panel->icon.c_str(), button,
                   {.filled = shown, .quiet = !shown}))
      clicked = panel->id;
    Tip(context, panel->title,
        panel->id == "console" ? "panel.console" : "panel.toggle." + panel->id);
    y += step;
  }

  y = origin.y + size.y + spacing - count * step;
  for (const Workspace &workspace : model.workspaces) {
    const std::string command = "workspace." + workspace.id;
    const bool active = &workspace == model.active;
    ImGui::SetCursorScreenPos(ImVec2(origin.x, y));
    if (IconButton(context, command.c_str(), workspace.icon.c_str(), button,
                   {.on = active, .quiet = !active}))
      RunCommand(context, command);
    Tip(context, workspace.name + " workspace", command);
    y += step;
  }
  return clicked;
}

} // namespace mosaic::editor
