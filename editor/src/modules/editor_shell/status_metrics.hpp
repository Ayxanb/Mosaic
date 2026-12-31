#pragma once

#include <array>

#include <imgui.h>

#include <mosaic/base/defines.hpp>

#include "modules/editor_shell/shell_widgets.hpp"

namespace mosaic::editor {

struct GraphicsServices;

/// The measurements that the user wants in the status bar, an App resource while the shell lives.
struct StatusItems {
  bool frame_time = true;
  bool resolution = true;
  bool gpu_memory = true;
  bool operator==(const StatusItems &) const = default;
};

struct StatusItem {
  const char *command; ///< Shows or hides it.
  const char *key;     ///< In the state file.
  const char *title;
  bool StatusItems::*shown;
};

inline constexpr std::array<StatusItem, 3> kStatusItems{{
    {"view.status.frame_time", "frame_time", "Frame Time", &StatusItems::frame_time},
    {"view.status.resolution", "resolution", "Resolution", &StatusItems::resolution},
    {"view.status.gpu_memory", "gpu_memory", "GPU Memory", &StatusItems::gpu_memory},
}};

/// Draws the chosen measurements so that they end at `right`, and returns where they begin; the
/// frame time if `frame_time`, the others if the App's StatusItems has them. Call inside the status
/// bar's window. What nothing measures is left out.
[[nodiscard]] f32 DrawStatusMetrics(const ShellContext &context, const GraphicsServices *graphics,
                                    bool frame_time, ImVec2 right, ImU32 color);

/// The menu that a right click on the status bar opens. Call inside its window.
void DrawStatusMenu(const ShellContext &context);

} // namespace mosaic::editor
