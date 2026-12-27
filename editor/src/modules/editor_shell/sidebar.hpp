#pragma once

#include <span>
#include <string>
#include <string_view>
#include <unordered_map>

#include <imgui.h>

#include <mosaic/base/defines.hpp>

#include "modules/editor_shell/shell_widgets.hpp"
#include "modules/editor_shell/workspace.hpp"

namespace mosaic::editor {

class UiFrame;

struct SidebarModel {
  std::span<const Workspace> workspaces{};
  const Workspace *active = nullptr;
  std::unordered_map<std::string, CompactEdge> *compact = nullptr;
};

/// The expanded sidebar in a rectangle of the current window: the action buttons, the workspace's
/// sidebar panels and the workspace icons. `card_fill` paints the panel cards, which a glass card
/// behind them makes unnecessary.
void DrawExpandedSidebar(const ShellContext &context, UiFrame &ui, const SidebarModel &model,
                         ImVec2 origin, ImVec2 size, bool card_fill);

/// The rail: the same buttons as a column, without panels.
void DrawRailSidebar(const ShellContext &context, const SidebarModel &model, ImVec2 origin,
                     ImVec2 size);

} // namespace mosaic::editor
