#include "modules/editor_shell/dock_layout.hpp"

#include <algorithm>
#include <format>
#include <optional>
#include <vector>

#include <imgui_internal.h>

#include "host/ui_frame.hpp"
#include "host/ui_registry.hpp"
#include "modules/editor_theme/imgui_style.hpp"

namespace mosaic::editor {

namespace {

constexpr f32 kSmallestShare = 0.05f;
constexpr f32 kLargestShare = 0.9f;

[[nodiscard]] std::string WindowName(const PanelDesc &panel) {
  return std::format("{}###{}", panel.title, panel.id);
}

[[nodiscard]] std::vector<const PanelDesc *> Existing(const UiRegistry &registry,
                                                      const std::vector<std::string> &ids) {
  std::vector<const PanelDesc *> panels;
  for (const std::string &id : ids) {
    if (const PanelDesc *panel = registry.FindPanel(id))
      panels.push_back(panel);
  }
  return panels;
}

/// The share of `length` that the region asks for.
[[nodiscard]] f32 Share(const ShellContext &context, const DockRegion &region, f32 length) {
  f32 share = region.fraction;
  if (region.size_px > 0.0f) {
    // ImGui shares out what the splitter leaves.
    const f32 room = length - context.Px(context.theme.geometry.content_gap_px);
    share = context.Px(region.size_px) / std::max(room, 1.0f);
  }
  return std::clamp(share, kSmallestShare, kLargestShare);
}

void HideTabBar(ImGuiDockNode &node, bool hide) {
  const int flags = node.LocalFlags & ~ImGuiDockNodeFlags_NoTabBar;
  node.SetLocalFlags(hide ? flags | ImGuiDockNodeFlags_NoTabBar : flags);
}

/// Whether the window belongs to a panel that fills it to the edges.
[[nodiscard]] bool IsFullBleed(const UiRegistry &panels, const ImGuiWindow &window) {
  return std::ranges::any_of(panels.Panels(), [&](const PanelDesc &panel) {
    return panel.full_bleed && ImHashStr(WindowName(panel).c_str()) == window.ID;
  });
}

void UpdateTabBars(const UiRegistry &panels, ImGuiDockNode &node) {
  if (node.IsSplitNode()) {
    UpdateTabBars(panels, *node.ChildNodes[0]);
    UpdateTabBars(panels, *node.ChildNodes[1]);
    return;
  }
  // Before its windows are drawn for the first time a node keeps what its layout says.
  if (!node.Windows.empty())
    HideTabBar(node, node.Windows.Size == 1 && IsFullBleed(panels, *node.Windows[0]));
}

void Dock(const std::vector<const PanelDesc *> &panels, ImGuiID node) {
  for (size_t i = 0u; i < panels.size(); ++i) {
    const std::string name = WindowName(*panels[i]);
    ImGui::DockBuilderDockWindow(name.c_str(), node);
    // A window that was in this node before keeps its old place among the tabs unless told.
    const auto order = static_cast<short>(i);
    if (ImGuiWindow *window = ImGui::FindWindowByName(name.c_str()))
      window->DockOrder = order;
    else if (ImGuiWindowSettings *settings = ImGui::FindWindowSettingsByID(ImHashStr(name.c_str())))
      settings->DockOrder = order;
  }
  if (!panels.empty()) {
    // The first tab is in front; ImGui derives a tab's id from its window's.
    const ImGuiID window = ImHashStr(WindowName(*panels.front()).c_str());
    ImGui::DockBuilderGetNode(node)->SelectedTabId = ImHashStr("#TAB", 0, window);
    HideTabBar(*ImGui::DockBuilderGetNode(node), panels.size() == 1u && panels.front()->full_bleed);
  }
}

/// Moves what `draw` appends to the list in front of everything that is already there, so that it
/// lies beneath a title and tabs that ImGui drew before.
template <typename Draw> void DrawBeneath(ImDrawList &list, Draw draw) {
  list.ChannelsMerge();
  list.AddDrawCmd();
  const int first = list.CmdBuffer.Size - 1;
  draw();
  std::rotate(list.CmdBuffer.begin(), list.CmdBuffer.begin() + first, list.CmdBuffer.end());
  list.AddDrawCmd(); // later geometry must not extend a command that moved
}

void DrawGlass(const ShellContext &context, ImGuiWindow &window) {
  DrawBeneath(*window.DrawList, [&] {
    DrawGlassSurface(*window.DrawList, window.Pos,
                     ImVec2(window.Pos.x + window.Size.x, window.Pos.y + window.Size.y),
                     window.WindowRounding, context.theme);
  });
}

void DrawCards(const ShellContext &context, const ImGuiDockNode &node) {
  if (node.IsSplitNode()) {
    DrawCards(context, *node.ChildNodes[0]);
    DrawCards(context, *node.ChildNodes[1]);
    return;
  }
  if (node.VisibleWindow == nullptr || !node.IsVisible)
    return;
  ImDrawList &bg = *ImGui::GetBackgroundDrawList();
  const ImVec2 min = node.Pos;
  const ImVec2 max(node.Pos.x + node.Size.x, node.Pos.y + node.Size.y);
  const f32 rounding = node.VisibleWindow->WindowRounding;
  bg.AddRectFilled(min, max, Color(context.theme.glass_overlays.surface), rounding);
  bg.AddRect(min, max, Color(context.theme.glass_overlays.border), rounding, 1.0f);
  if (context.theme.polarity == ThemePolarity::Dark && node.Size.x > 2.0f * rounding + 4.0f) {
    bg.AddLine(ImVec2(min.x + rounding, min.y + 0.5f), ImVec2(max.x - rounding, min.y + 0.5f),
               IM_COL32(255, 255, 255, 16), 1.0f);
  }
}

} // namespace

std::string LayoutKey(const Workspace &workspace, const UiRegistry &panels, f32 scale) {
  std::string key = std::format("{}", scale);
  const auto add = [&](const std::vector<std::string> &ids) {
    key += ';';
    for (const PanelDesc *panel : Existing(panels, ids))
      key += std::format("{},", panel->id);
  };
  add(workspace.center);
  add(workspace.right.panels);
  key += std::format("{}/{}", workspace.right.size_px, workspace.right.fraction);
  add(workspace.bottom.panels);
  key += std::format("{}/{}", workspace.bottom.size_px, workspace.bottom.fraction);
  return key;
}

void ForgetPanelWindows(const UiRegistry &panels) {
  for (const PanelDesc &panel : panels.Panels()) {
    if (ImGuiWindow *window = ImGui::FindWindowByName(WindowName(panel).c_str()))
      window->LastFrameActive = -1;
  }
}

void BuildLayout(const ShellContext &context, ImGuiID dockspace, const Workspace &workspace,
                 ImVec2 size) {
  ImGui::DockBuilderRemoveNode(dockspace);
  ImGui::DockBuilderAddNode(dockspace, ImGuiDockNodeFlags_DockSpace);
  ImGui::DockBuilderSetNodeSize(dockspace, size);

  const auto center = Existing(context.panels, workspace.center);
  const auto right = Existing(context.panels, workspace.right.panels);
  const auto bottom = Existing(context.panels, workspace.bottom.panels);
  ImGuiID rest = dockspace;
  if (!right.empty()) {
    const ImGuiID node = ImGui::DockBuilderSplitNode(
        rest, ImGuiDir_Right, Share(context, workspace.right, size.x), nullptr, &rest);
    Dock(right, node);
  }
  if (!bottom.empty()) {
    const ImGuiID node = ImGui::DockBuilderSplitNode(
        rest, ImGuiDir_Down, Share(context, workspace.bottom, size.y), nullptr, &rest);
    Dock(bottom, node);
  }
  Dock(center, rest);
  ImGui::DockBuilderFinish(dockspace);
}

void UpdateTabBars(const UiRegistry &panels, ImGuiID dockspace) {
  if (ImGuiDockNode *root = ImGui::DockBuilderGetNode(dockspace))
    UpdateTabBars(panels, *root);
}

void DrawPanelWindows(const ShellContext &context, UiFrame &ui, const Workspace &workspace,
                      const std::unordered_set<std::string> &extra,
                      std::unordered_set<std::string> &hidden,
                      std::unordered_set<std::string> &locked,
                      std::unordered_map<std::string, CompactEdge> &compact,
                      std::vector<std::string> &closed_extra) {
  const ThemeTokens::Geometry &geometry = context.theme.geometry;
  std::unordered_set<std::string> seen;
  for (const std::vector<std::string> *ids :
       {&workspace.center, &workspace.right.panels, &workspace.bottom.panels}) {
    for (const PanelDesc *panel : Existing(context.panels, *ids)) {
      seen.insert(panel->id);
      if (hidden.contains(panel->id) || (panel->id != "viewport" && compact.contains(panel->id))) {
        continue;
      }
      ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding,
                          context.Px(panel->full_bleed ? geometry.viewport_rounding_px
                                                       : geometry.panel_rounding_px));
      if (panel->full_bleed)
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
      const bool allow_collapse =
          panel->id != "viewport" && panel->collapsible && !locked.contains(panel->id);
      bool open = true;
      bool *const p_open = allow_collapse ? &open : nullptr;
      const bool visible =
          ImGui::Begin(WindowName(*panel).c_str(), p_open,
                       ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoFocusOnAppearing);
      ImGui::PopStyleVar(panel->full_bleed ? 2 : 1);
      std::optional<CompactEdge> compact_edge;
      if (panel->id != "viewport") {
        const std::string ctx_id = "##panel_ctx_" + panel->id;
        if (ImGui::BeginPopupContextWindow(ctx_id.c_str(), ImGuiPopupFlags_MouseButtonRight |
                                                               ImGuiPopupFlags_NoOpenOverItems)) {
          if (ImGui::MenuItem("Compact to Right Edge")) {
            compact_edge = CompactEdge::Right;
          }
          if (ImGui::MenuItem("Compact to Bottom Edge")) {
            compact_edge = CompactEdge::Bottom;
          }
          if (panel->collapsible) {
            ImGui::Separator();
            if (ImGui::MenuItem("Collapse Panel", nullptr, false, allow_collapse)) {
              open = false;
            }
            bool can_collapse = !locked.contains(panel->id);
            if (ImGui::MenuItem("Collapsible", nullptr, &can_collapse)) {
              if (can_collapse) {
                locked.erase(panel->id);
              } else {
                locked.insert(panel->id);
              }
            }
          }
          ImGui::EndPopup();
        }
      }
      if (visible)
        panel->draw(ui);
      ImGui::End();
      if (compact_edge) {
        compact[panel->id] = *compact_edge;
        hidden.erase(panel->id);
      } else if (!open) {
        hidden.insert(panel->id);
      }
    }
  }
  for (const PanelDesc &panel : context.panels.Panels()) {
    if (seen.contains(panel.id) || !extra.contains(panel.id) || compact.contains(panel.id)) {
      continue;
    }
    ImGui::SetNextWindowSize(ImVec2(context.Px(640.0f), context.Px(260.0f)),
                             ImGuiCond_FirstUseEver);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, context.Px(geometry.panel_rounding_px));
    bool open = true;
    const bool visible =
        ImGui::Begin(WindowName(panel).c_str(), &open,
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoFocusOnAppearing);
    ImGui::PopStyleVar();
    std::optional<CompactEdge> compact_edge;
    if (panel.id != "viewport") {
      const std::string ctx_id = "##extra_ctx_" + panel.id;
      if (ImGui::BeginPopupContextWindow(ctx_id.c_str(), ImGuiPopupFlags_MouseButtonRight |
                                                             ImGuiPopupFlags_NoOpenOverItems)) {
        if (ImGui::MenuItem("Compact to Right Edge")) {
          compact_edge = CompactEdge::Right;
        }
        if (ImGui::MenuItem("Compact to Bottom Edge")) {
          compact_edge = CompactEdge::Bottom;
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Close Panel")) {
          open = false;
        }
        ImGui::EndPopup();
      }
    }
    if (visible)
      panel.draw(ui);
    ImGui::End();
    if (compact_edge) {
      compact[panel.id] = *compact_edge;
    } else if (!open) {
      closed_extra.push_back(panel.id);
    }
  }
}

void DrawCollapsedTabs(const ShellContext &context, const Workspace &workspace, ImVec2 dock_pos,
                       ImVec2 dock_size, std::unordered_set<std::string> &hidden,
                       const std::unordered_map<std::string, CompactEdge> &compact) {
  if (hidden.empty())
    return;
  const auto collect = [&](const std::vector<std::string> &ids) {
    std::vector<const PanelDesc *> collapsed;
    for (const PanelDesc *panel : Existing(context.panels, ids)) {
      if (hidden.contains(panel->id) && !compact.contains(panel->id))
        collapsed.push_back(panel);
    }
    return collapsed;
  };
  const auto right = collect(workspace.right.panels);
  const auto bottom = collect(workspace.bottom.panels);
  const auto center = collect(workspace.center);
  if (right.empty() && bottom.empty() && center.empty())
    return;

  const f32 pad = context.Px(6.0f);
  const f32 chip_h = context.Px(24.0f);
  const ImVec2 mouse = ImGui::GetIO().MousePos;
  const bool clicked = ImGui::IsMouseClicked(ImGuiMouseButton_Left);
  ImDrawList &fg = *ImGui::GetForegroundDrawList();
  const f32 rounding = context.Px(context.theme.geometry.control_rounding_px);

  const auto draw_chip = [&](const PanelDesc *panel, ImVec2 min, ImVec2 max) {
    const bool hovered = ImGui::IsMousePosValid() && mouse.x >= min.x && mouse.x <= max.x &&
                         mouse.y >= min.y && mouse.y <= max.y;
    const ImU32 fill = hovered ? Color(context.theme.colors.accent, 0.28f)
                               : Color(context.theme.glass_overlays.surface);
    const ImU32 border = hovered ? Color(context.theme.colors.accent, 0.85f)
                                 : Color(context.theme.glass_overlays.border);
    const ImU32 text =
        hovered ? Color(context.theme.colors.text_primary) : Color(context.theme.colors.text_muted);
    fg.AddRectFilled(min, max, fill, rounding);
    fg.AddRect(min, max, border, rounding, 1.0f);
    const std::string label =
        panel->icon.empty() ? panel->title : std::format("{}  {}", panel->icon, panel->title);
    const ImVec2 ts = ImGui::CalcTextSize(label.c_str());
    fg.AddText(ImVec2(std::floor(min.x + (max.x - min.x - ts.x) * 0.5f),
                      std::floor(min.y + (max.y - min.y - ts.y) * 0.5f)),
               text, label.c_str());
    if (hovered) {
      ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
      if (clicked) {
        hidden.erase(panel->id);
      }
    }
  };

  // Right-edge collapsed panels stack vertically near the top-right of the dock.
  f32 ry = dock_pos.y + pad;
  for (const PanelDesc *panel : right) {
    const std::string label =
        panel->icon.empty() ? panel->title : std::format("{}  {}", panel->icon, panel->title);
    const f32 w = ImGui::CalcTextSize(label.c_str()).x + context.Px(16.0f);
    const ImVec2 max(dock_pos.x + dock_size.x - context.Px(2.0f), ry + chip_h);
    const ImVec2 min(max.x - w, ry);
    draw_chip(panel, min, max);
    ry += chip_h + context.Px(4.0f);
  }

  // Bottom (and any collapsed center) panels line up cleanly along the bottom-right edge.
  f32 bx = dock_pos.x + dock_size.x - context.Px(2.0f);
  const auto draw_bottom = [&](const std::vector<const PanelDesc *> &list) {
    for (const PanelDesc *panel : list) {
      const std::string label =
          panel->icon.empty() ? panel->title : std::format("{}  {}", panel->icon, panel->title);
      const f32 w = ImGui::CalcTextSize(label.c_str()).x + context.Px(16.0f);
      const ImVec2 max(bx, dock_pos.y + dock_size.y - context.Px(2.0f));
      const ImVec2 min(bx - w, max.y - chip_h);
      draw_chip(panel, min, max);
      bx -= w + context.Px(4.0f);
    }
  };
  draw_bottom(bottom);
  draw_bottom(center);
}

void DrawPanelSurfaces(const ShellContext &context, ImGuiID dockspace, const Workspace &workspace,
                       const std::unordered_set<std::string> &extra,
                       const std::unordered_set<std::string> &hidden,
                       const std::unordered_map<std::string, CompactEdge> &compact) {
  if (const ImGuiDockNode *root = ImGui::DockBuilderGetNode(dockspace))
    DrawCards(context, *root);

  std::vector<ImGuiWindow *> floating;
  const auto collect = [&](const PanelDesc *panel) {
    ImGuiWindow *window = ImGui::FindWindowByName(WindowName(*panel).c_str());
    if (window == nullptr)
      return;
    if (ImGuiDockNode *node = window->DockNode) {
      // Panels that float together share their node's host window; when a floating node shrinks
      // back to a single window, ImGui hides HostWindow (nullptr) and renders the window directly.
      const ImGuiDockNode *root = ImGui::DockNodeGetRootNode(node);
      if (root->ID == dockspace) {
        window = nullptr;
      } else if (root->HostWindow != nullptr) {
        window = root->HostWindow;
      }
    }
    if (window != nullptr && window->Active && !window->Hidden &&
        std::ranges::find(floating, window) == floating.end())
      floating.push_back(window);
  };
  for (const std::vector<std::string> *ids :
       {&workspace.center, &workspace.right.panels, &workspace.bottom.panels}) {
    for (const PanelDesc *panel : Existing(context.panels, *ids)) {
      if (!hidden.contains(panel->id) && (panel->id == "viewport" || !compact.contains(panel->id)))
        collect(panel);
    }
  }
  for (const PanelDesc &panel : context.panels.Panels()) {
    if (extra.contains(panel.id) && !compact.contains(panel.id))
      collect(&panel);
  }
  for (ImGuiWindow *window : floating)
    DrawGlass(context, *window);
}

} // namespace mosaic::editor
