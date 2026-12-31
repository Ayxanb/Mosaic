#pragma once

#include <optional>
#include <string>

#include <imgui.h>

#include <mosaic/base/defines.hpp>

#include "modules/editor_shell/panel_layout.hpp"
#include "modules/editor_shell/shell_widgets.hpp"
#include "modules/editor_shell/workspace.hpp"

namespace mosaic::editor {

struct PanelDesc;
class UiFrame;

/// What a saved layout was made from: the scale and the panels of each region that exist.
[[nodiscard]] std::string LayoutKey(const Workspace &workspace, const UiRegistry &panels,
                                    f32 scale);

/// The UI scale a layout with this key was saved at; nothing when the preset or its panels have
/// changed since, so that the layout no longer fits.
[[nodiscard]] std::optional<f32> SavedLayoutScale(std::string_view key, const Workspace &workspace,
                                                  const UiRegistry &panels);

/// Multiplies the sizes that the dock nodes under `dockspace` are laid out from.
void RescaleLayout(ImGuiID dockspace, f32 ratio);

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

/// The windows of the panels that `shown` has in the dock or floating. Their close buttons and
/// menus change `own`. Returns the id of a panel that asked to be maximized, or nothing.
[[nodiscard]] std::string DrawPanelWindows(const ShellContext &context, UiFrame &ui,
                                           const Workspace &workspace, const PanelLayout &shown,
                                           PanelLayout &own);

/// The panel whose window has the keyboard; null for none.
[[nodiscard]] const PanelDesc *FocusedPanel(const UiRegistry &panels);

/// The cards behind the docked panels and the glass behind the floating ones. Call after the panel
/// windows of the frame.
void DrawPanelSurfaces(const ShellContext &context, ImGuiID dockspace, const Workspace &workspace,
                       const PanelLayout &shown);

} // namespace mosaic::editor
