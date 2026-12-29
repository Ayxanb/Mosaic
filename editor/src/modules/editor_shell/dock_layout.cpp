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
               Color(context.theme.glass_overlays.border, 0.5f), 1.0f);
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

std::string DrawPanelWindows(const ShellContext &context, UiFrame &ui, const Workspace &workspace,
                             const PanelLayout &shown, PanelLayout &own) {
  const ThemeTokens::Geometry &geometry = context.theme.geometry;
  std::string maximize;
  const auto draw = [&](const PanelDesc &panel) {
    const bool docked = Names(workspace, panel.id);
    const bool main = panel.id == "viewport";
    if (!docked)
      ImGui::SetNextWindowSize(ImVec2(context.Px(640.0f), context.Px(260.0f)),
                               ImGuiCond_FirstUseEver);
    ImGui::PushStyleVar(
        ImGuiStyleVar_WindowRounding,
        context.Px(panel.full_bleed ? geometry.viewport_rounding_px : geometry.panel_rounding_px));
    if (panel.full_bleed)
      ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    const bool closable = !docked || (!main && panel.collapsible && !own.locked.contains(panel.id));
    bool open = true;
    const bool visible =
        ImGui::Begin(WindowName(panel).c_str(), closable ? &open : nullptr,
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoFocusOnAppearing);
    ImGui::PopStyleVar(panel.full_bleed ? 2 : 1);
    std::optional<Edge> edge;
    if (!main && ImGui::BeginPopupContextWindow(("##panel_ctx_" + panel.id).c_str(),
                                                ImGuiPopupFlags_MouseButtonRight |
                                                    ImGuiPopupFlags_NoOpenOverItems)) {
      if (ImGui::MenuItem("Maximize"))
        maximize = panel.id;
      ImGui::Separator();
      if (ImGui::MenuItem("Auto-hide at the Right Edge"))
        edge = Edge::Right;
      if (ImGui::MenuItem("Auto-hide at the Bottom Edge"))
        edge = Edge::Bottom;
      if (ImGui::MenuItem("Hide", nullptr, false, closable))
        open = false;
      if (docked && panel.collapsible) {
        ImGui::Separator();
        bool locked = own.locked.contains(panel.id);
        if (ImGui::MenuItem("Lock Open", nullptr, &locked)) {
          if (locked)
            own.locked.insert(panel.id);
          else
            own.locked.erase(panel.id);
        }
      }
      ImGui::EndPopup();
    }
    if (visible)
      panel.draw(ui);
    ImGui::End();
    if (edge)
      own.AutoHide(panel.id, *edge);
    else if (!open)
      own.Hide(workspace, panel.id);
  };
  const auto here = [&](const PanelDesc &panel) {
    return shown.IsShown(workspace, panel.id) && !shown.auto_hide.contains(panel.id);
  };
  for (const std::vector<std::string> *ids :
       {&workspace.center, &workspace.right.panels, &workspace.bottom.panels}) {
    for (const PanelDesc *panel : Existing(context.panels, *ids)) {
      if (here(*panel))
        draw(*panel);
    }
  }
  for (const PanelDesc &panel : context.panels.Panels()) {
    if (!Names(workspace, panel.id) && here(panel))
      draw(panel);
  }
  return maximize;
}

void DrawHiddenTabs(const ShellContext &context, const Workspace &workspace, ImVec2 dock_pos,
                    ImVec2 dock_size, PanelLayout &own) {
  const auto draw = [&](const char *window, const std::vector<std::string> &ids, ImVec2 pos,
                        ImVec2 pivot, bool stacked) {
    std::vector<const PanelDesc *> hidden = Existing(context.panels, ids);
    std::erase_if(hidden,
                  [&](const PanelDesc *panel) { return own.IsShown(workspace, panel->id); });
    if (hidden.empty())
      return;
    const ThemeTokens &theme = context.theme;
    ImGui::SetNextWindowPos(pos, ImGuiCond_Always, pivot);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(context.Px(4.0f), context.Px(4.0f)));
    ImGui::Begin(window, nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground |
                     ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoFocusOnAppearing |
                     ImGuiWindowFlags_AlwaysAutoResize);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_Button, ToImVec4(theme.glass_overlays.surface));
    ImGui::PushStyleColor(ImGuiCol_Text, ToImVec4(theme.colors.text_muted));
    const PanelDesc *clicked = nullptr;
    for (const PanelDesc *panel : hidden) {
      if (!stacked && panel != hidden.front())
        ImGui::SameLine();
      const std::string label =
          panel->icon.empty() ? std::format("{}##{}", panel->title, panel->id)
                              : std::format("{}  {}##{}", panel->icon, panel->title, panel->id);
      if (ImGui::Button(label.c_str(), ImVec2(0.0f, context.Px(24.0f))))
        clicked = panel;
      ImGui::SetItemTooltip("Show %s", panel->title.c_str());
    }
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar();
    ImGui::End();
    ImGui::PopStyleVar(3);
    if (clicked != nullptr)
      own.Dock(workspace, clicked->id);
  };
  const f32 inset = context.Px(2.0f);
  const ImVec2 max(dock_pos.x + dock_size.x - inset, dock_pos.y + dock_size.y - inset);
  // Below the view cube of the viewport.
  draw(kHiddenRightWindow, workspace.right.panels, ImVec2(max.x, dock_pos.y + dock_size.y * 0.3f),
       ImVec2(1.0f, 0.0f), true);
  std::vector<std::string> bottom = workspace.bottom.panels;
  bottom.insert(bottom.end(), workspace.center.begin(), workspace.center.end());
  draw(kHiddenBottomWindow, bottom, max, ImVec2(1.0f, 1.0f), false);
}

const PanelDesc *FocusedPanel(const UiRegistry &panels) {
  const ImGuiWindow *focused = ImGui::GetCurrentContext()->NavWindow;
  if (focused == nullptr)
    return nullptr;
  const auto it = std::ranges::find_if(panels.Panels(), [&](const PanelDesc &panel) {
    return ImHashStr(WindowName(panel).c_str()) == focused->RootWindow->ID;
  });
  return it != panels.Panels().end() ? &*it : nullptr;
}

void DrawPanelSurfaces(const ShellContext &context, ImGuiID dockspace, const Workspace &workspace,
                       const PanelLayout &shown) {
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
  for (const PanelDesc &panel : context.panels.Panels()) {
    if (shown.IsShown(workspace, panel.id) && !shown.auto_hide.contains(panel.id))
      collect(&panel);
  }
  for (ImGuiWindow *window : floating)
    DrawGlass(context, *window);
}

} // namespace mosaic::editor
