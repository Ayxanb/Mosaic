#include "modules/editor_shell/hit_test.hpp"

#include <algorithm>

namespace mosaic::editor {

window::HitTest ClassifyPoint(const HitRegions &regions, i32 x, i32 y) noexcept {
  using window::HitTest;
  if (!regions.maximized) {
    const bool left = x < regions.border;
    const bool right = x >= regions.width - regions.border;
    if (y < regions.border)
      return left ? HitTest::TopLeft : right ? HitTest::TopRight : HitTest::Top;
    if (y >= regions.height - regions.border)
      return left ? HitTest::BottomLeft : right ? HitTest::BottomRight : HitTest::Bottom;
    if (left)
      return HitTest::Left;
    if (right)
      return HitTest::Right;
  }
  if (y >= regions.title_height ||
      std::ranges::any_of(regions.client,
                          [x, y](const PixelRect &rect) { return rect.Contains(x, y); }))
    return HitTest::Client;
  return HitTest::Caption;
}

} // namespace mosaic::editor
