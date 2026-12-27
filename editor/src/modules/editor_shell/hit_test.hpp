#pragma once

#include <span>

#include <mosaic/base/defines.hpp>
#include <mosaic/platform/window.hpp>

namespace mosaic::editor {

/// Window pixels; left and top are inside, right and bottom are not.
struct PixelRect {
  i32 left = 0;
  i32 top = 0;
  i32 right = 0;
  i32 bottom = 0;

  [[nodiscard]] bool Contains(i32 x, i32 y) const noexcept {
    return x >= left && x < right && y >= top && y < bottom;
  }
};

/// What the hit test of the borderless window needs to know, in pixels.
struct HitRegions {
  i32 width = 0;
  i32 height = 0;
  i32 title_height = 0;
  i32 border = 0; ///< Width of the resize border.
  bool maximized = false;
  std::span<const PixelRect> client{}; ///< What takes the mouse inside the title bar.
};

/// The resize border on every edge and corner, unless maximized; then the title bar, which drags
/// the window except over `client`; everything else is Client.
[[nodiscard]] window::HitTest ClassifyPoint(const HitRegions &regions, i32 x, i32 y) noexcept;

} // namespace mosaic::editor
