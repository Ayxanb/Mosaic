#pragma once

#include <glm/vec2.hpp>
#include <glm/vec4.hpp>

#include <mosaic/base/defines.hpp>

#include "modules/editor_theme/theme_tokens.hpp"

namespace mosaic::editor {

/// Where a color is on the field of the gradient editor: the hue from left to right, full
/// saturation at the top and none at the bottom, both 0 to 1. Its brightness is apart from that.
struct FieldColor {
  glm::vec2 position{0.0f};
  f32 brightness = 0.0f; ///< 0 to 1, that of the strongest channel.
};
[[nodiscard]] FieldColor ToField(const glm::vec4 &color) noexcept;
[[nodiscard]] glm::vec4 FromField(const FieldColor &field) noexcept;

/// Puts a stop between the first two; for a gradient that has three it does nothing. The picture
/// stays the same.
void AddStop(ThemeGradient &gradient) noexcept;
/// Does nothing for a gradient of two stops.
void RemoveStop(ThemeGradient &gradient, u32 stop) noexcept;

/// The contrast ratio of WCAG 2, 1 to 21, of opaque colors.
[[nodiscard]] f32 Contrast(const glm::vec4 &a, const glm::vec4 &b) noexcept;
/// The lowest contrast that normal text should have.
inline constexpr f32 kReadableContrast = 4.5f;
/// The lowest contrast of the theme's text colors with the surface over any stop of the gradient.
[[nodiscard]] f32 WorstTextContrast(const ThemeTokens &tokens) noexcept;

} // namespace mosaic::editor
