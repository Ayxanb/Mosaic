#pragma once

#include <mosaic/base/defines.hpp>
#include <mosaic/base/export.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/math/math.hpp>
#include <mosaic/ui/components.hpp>

namespace mosaic::ui {

/// Buttons clicked during one UpdateUILayoutAndButtons call.
struct UIUpdateResult {
  u32 clicked_count = 0u;
  ecs::Entity last_clicked = ecs::InvalidEntity;
};

/// True if (mx, my) lies inside [x, x + w) x [y, y + h).
[[nodiscard]] constexpr bool HitTestRect(f32 mx, f32 my, f32 x, f32 y, f32 w, f32 h) noexcept {
  return w > 0.0f && h > 0.0f && mx >= x && mx < (x + w) && my >= y && my < (y + h);
}

/// Computes an anchored and pivoted rectangle origin inside parent_pos/parent_size.
[[nodiscard]] constexpr glm::vec2 AnchoredPos(glm::vec2 anchor, glm::vec2 pivot, glm::vec2 offset,
                                              glm::vec2 size, glm::vec2 parent_pos,
                                              glm::vec2 parent_size) noexcept {
  return parent_pos + anchor * parent_size + offset - pivot * size;
}

/// Resolves an entity's screen-space position and size from its UILayoutBoxComponent or authored
/// widget component.
[[nodiscard]] MOSAIC_UI_API bool ResolveRect(const ecs::World &world, ecs::Entity e, glm::vec2 vp,
                                             glm::vec2 &pos, glm::vec2 &sz) noexcept;

/// Computes anchored/pivoted UI rects, lays out UIVerticalBoxComponent and UIHorizontalBoxComponent
/// hierarchies via UINodeComponent, and updates ButtonComponent hover/press/click state from the
/// mouse position in viewport pixels.
MOSAIC_UI_API UIUpdateResult UpdateUILayoutAndButtons(ecs::World &world, glm::vec2 viewport_px,
                                                      glm::vec2 mouse_px, bool mouse_down);

} // namespace mosaic::ui
