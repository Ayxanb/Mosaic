#pragma once

#include <functional>
#include <map>
#include <set>
#include <string>
#include <string_view>

#include <mosaic/base/defines.hpp>

#include "modules/editor_shell/workspace.hpp"

namespace mosaic::editor {

/// An edge of the window that a drawer slides out of.
enum class Edge : u8 { Left, Right, Bottom };

/// How the user has arranged the panels of a workspace, on top of its preset. Ids of panels that
/// do not exist at the moment are kept.
struct PanelLayout {
  std::set<std::string, std::less<>> opened{}; ///< Shown although the workspace does not name them.
  /// Not shown although the workspace names them, in its dock or its sidebar.
  std::set<std::string, std::less<>> hidden{};
  std::set<std::string, std::less<>> locked{}; ///< Without a close button.
  /// In a drawer of the right or the bottom edge.
  std::map<std::string, Edge, std::less<>> auto_hide{};

  /// Whether the panel is in the dock, floating or in a drawer.
  [[nodiscard]] bool IsShown(const Workspace &workspace, std::string_view id) const;
  /// Whether the sidebar has the panel, which shows it unless it is folded away.
  [[nodiscard]] bool IsInSidebar(const Workspace &workspace, std::string_view id) const;
  /// Shows or hides one panel of the sidebar. A folded sidebar comes out with that panel alone, and
  /// one that would be empty folds instead.
  void ToggleInSidebar(const Workspace &workspace, std::string_view id, SidebarMode &sidebar);
  /// Shows a panel that is not in its place, and hides one that is.
  void Toggle(const Workspace &workspace, std::string_view id);
  void Hide(const Workspace &workspace, std::string_view id);
  /// Moves a panel into the drawer of an edge. The viewport stays where it is.
  void AutoHide(std::string_view id, Edge edge);
  /// Takes a panel out of its drawer, back to its place.
  void Dock(const Workspace &workspace, std::string_view id);

  bool operator==(const PanelLayout &) const = default;
};

/// Whether the preset has the panel in one of its docked regions.
[[nodiscard]] bool Names(const Workspace &workspace, std::string_view id);
/// Whether the preset has the panel in its sidebar.
[[nodiscard]] bool BelongsInSidebar(const Workspace &workspace, std::string_view id);

} // namespace mosaic::editor
