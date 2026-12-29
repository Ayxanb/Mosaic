#pragma once

#include <optional>
#include <string>

#include <imgui.h>

#include <mosaic/base/defines.hpp>

#include "modules/editor_shell/panel_layout.hpp"
#include "modules/editor_shell/shell_widgets.hpp"
#include "modules/editor_shell/spring.hpp"

namespace mosaic::editor {

/// Dragging the free edge of something that is fastened to an edge of the window.
struct EdgeDrag {
  bool active = false;
  f32 offset = 0.0f; ///< From the mouse to the free edge when the drag began.
};

/// A card that slides over the content when the mouse rests at an edge of the window, and back some
/// time after it has left.
struct Drawer {
  Spring slide{}; ///< 0 hidden, 1 out.
  bool open = false;
  f32 dwell = 0.0f; ///< Seconds that the mouse has been at the edge.
  f32 idle = 0.0f;  ///< Seconds since it left the open drawer.
  EdgeDrag drag{};
  std::string panel{}; ///< The tab in front, for a drawer of panels.
};

struct DrawerDesc {
  const char *window = "";
  Edge edge = Edge::Left;
  ImVec2 min{}; ///< The area that it slides over, in pixels.
  ImVec2 max{};
  f32 size = 0.0f; ///< Across the edge, with its limits.
  f32 smallest = 0.0f;
  f32 largest = 0.0f;
  f32 *user_size = nullptr; ///< Written while its free edge is dragged; at a UI scale of 1.
  f32 padding = 0.0f;
  bool handle = true; ///< A mark at the edge tells that there is a drawer.
};

/// Moves the drawer and begins its window. Call EndDrawer when it returns true. `pointer` is empty
/// while the mouse is not over the editor's window.
[[nodiscard]] bool BeginDrawer(const ShellContext &context, const DrawerDesc &desc, Drawer &drawer,
                               std::optional<ImVec2> pointer, f32 delta_seconds);
void EndDrawer(const ShellContext &context, const DrawerDesc &desc, Drawer &drawer);

/// A strip along the free edge of the current window's content that resizes it. A double click
/// goes back to the default size, 0. `free_edge` and `fixed_edge` are coordinates across the edge.
struct ResizeEdge {
  const char *id = "";
  Edge edge = Edge::Left;
  ImVec2 min{};
  ImVec2 size{};
  f32 free_edge = 0.0f;
  f32 fixed_edge = 0.0f;
  f32 smallest = 0.0f;
  f32 largest = 0.0f;
};
void DrawResizeEdge(const ShellContext &context, const ResizeEdge &spec, f32 &user_size,
                    EdgeDrag &drag);

} // namespace mosaic::editor
