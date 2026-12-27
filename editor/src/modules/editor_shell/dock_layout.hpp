#pragma once

#include <string>
#include <unordered_map>
#include <unordered_set>

#include <imgui.h>

#include <mosaic/base/defines.hpp>

#include "modules/editor_shell/shell_widgets.hpp"
#include "modules/editor_shell/workspace.hpp"

namespace mosaic::editor {

struct PanelDesc;
class UiFrame;

/// What a saved layout was made from: the scale and the panels of each region that exist.
[[nodiscard]] std::string LayoutKey(const Workspace &workspace, const UiRegistry &panels,
                                    f32 scale);

/// Call after clearing ImGui's settings. ImGui adds a window that was just shown to its node ahead
/// of a new one, which would lose the order of the tabs; this makes all panels join as they are
/// drawn.
void ForgetPanelWindows(const UiRegistry &panels);

/// Replaces the dock space's nodes with the workspace's preset, in an area of `size`.
void BuildLayout(const ShellContext &context, ImGuiID dockspace, const Workspace &workspace,
                 ImVec2 size);

/// Hides the tabs of a full-bleed panel that has its place to itself, so that nothing but its
/// picture shows. Call before the dock space is drawn.
void UpdateTabBars(const UiRegistry &panels, ImGuiID dockspace);

/// The windows of every panel that the workspace names (unless hidden or compacted), plus any extra
/// panels opened by the user. Returns panels whose close button was clicked among the extra set.
void DrawPanelWindows(const ShellContext &context, UiFrame &ui, const Workspace &workspace,
                      const std::unordered_set<std::string> &extra,
                      std::unordered_set<std::string> &hidden,
                      std::unordered_set<std::string> &locked,
                      std::unordered_map<std::string, CompactEdge> &compact,
                      std::vector<std::string> &closed_extra);

/// Subtle edge restore pills for workspace panels that the user collapsed. Clicking a pill
/// restores the panel immediately.
void DrawCollapsedTabs(const ShellContext &context, const Workspace &workspace, ImVec2 dock_pos,
                       ImVec2 dock_size, std::unordered_set<std::string> &hidden,
                       const std::unordered_map<std::string, CompactEdge> &compact);

/// The cards behind the docked panels and the glass behind the floating ones. Call after the panel
/// windows of the frame.
void DrawPanelSurfaces(const ShellContext &context, ImGuiID dockspace, const Workspace &workspace,
                       const std::unordered_set<std::string> &extra,
                       const std::unordered_set<std::string> &hidden,
                       const std::unordered_map<std::string, CompactEdge> &compact);

} // namespace mosaic::editor
