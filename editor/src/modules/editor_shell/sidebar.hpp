#pragma once

#include <span>
#include <string>
#include <string_view>

#include <imgui.h>

#include <mosaic/base/defines.hpp>

#include "modules/editor_shell/panel_layout.hpp"
#include "modules/editor_shell/shell_widgets.hpp"
#include "modules/editor_shell/workspace.hpp"

namespace mosaic::editor {

class UiFrame;
struct PanelDesc;

struct SidebarModel {
  std::span<const Workspace> workspaces{};
  const Workspace *active = nullptr;
  const PanelLayout *shown = nullptr; ///< What to draw.
  PanelLayout *own = nullptr;         ///< What the menus of the panels change.
};

/// The expanded sidebar in a rectangle of the current window: the action buttons, the workspace's
/// sidebar panels and the workspace icons. `card_fill` paints the panel cards, which a glass card
/// behind them makes unnecessary.
void DrawExpandedSidebar(const ShellContext &context, UiFrame &ui, const SidebarModel &model,
                         ImVec2 origin, ImVec2 size, bool card_fill);

/// One panel under its title, without a dock. The title has a menu when there is a `layout` for it
/// to change.
void DrawPanelCard(const ShellContext &context, UiFrame &ui, const PanelDesc &panel, ImVec2 origin,
                   ImVec2 size, bool card_fill, PanelLayout *layout);

/// The rail: the same buttons as a column, without panels.
void DrawRailSidebar(const ShellContext &context, const SidebarModel &model, ImVec2 origin,
                     ImVec2 size);

} // namespace mosaic::editor
