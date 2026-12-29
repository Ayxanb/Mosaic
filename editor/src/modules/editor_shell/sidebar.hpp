#pragma once

#include <functional>
#include <span>
#include <string>
#include <string_view>

#include <imgui.h>

#include <mosaic/base/defines.hpp>

#include "modules/editor_shell/drawer.hpp"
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
  std::function<bool(std::string_view)> is_visible{};
  f32 *lower_px = nullptr; ///< Height of the lower one of two panels; 0 divides evenly.
  EdgeDrag *divider = nullptr;
};

/// The rail in a rectangle of the current window: a button for each panel of the workspace, which
/// shows or hides it, and one for each workspace. Returns the id of the panel that was clicked.
[[nodiscard]] std::string DrawRail(const ShellContext &context, const SidebarModel &model,
                                   ImVec2 origin, ImVec2 size);

/// The panels of the workspace's sidebar, one below the other. `card_fill` paints their cards,
/// which a glass card behind them makes unnecessary.
void DrawSidebarPanels(const ShellContext &context, UiFrame &ui, const SidebarModel &model,
                       ImVec2 origin, ImVec2 size, bool card_fill);

/// One panel under its title, without a dock. The title has a menu when there is a `layout` for it
/// to change.
void DrawPanelCard(const ShellContext &context, UiFrame &ui, const PanelDesc &panel, ImVec2 origin,
                   ImVec2 size, bool card_fill, PanelLayout *layout);

} // namespace mosaic::editor
