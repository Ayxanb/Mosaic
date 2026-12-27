#include "modules/editor_theme_studio/theme_colors.hpp"

#include <algorithm>
#include <cmath>

#include <glm/common.hpp>

namespace mosaic::editor {

FieldColor ToField(const glm::vec4 &color) noexcept {
  const f32 high = std::max({color.r, color.g, color.b});
  const f32 range = high - std::min({color.r, color.g, color.b});
  FieldColor field{.position = {0.0f, 1.0f}, .brightness = high};
  if (range <= 0.0f) {
    return field; // a grey has no hue
  }
  f32 sixth = 0.0f;
  if (high == color.r) {
    sixth = (color.g - color.b) / range;
  } else if (high == color.g) {
    sixth = 2.0f + (color.b - color.r) / range;
  } else {
    sixth = 4.0f + (color.r - color.g) / range;
  }
  field.position = {(sixth < 0.0f ? sixth + 6.0f : sixth) / 6.0f, 1.0f - range / high};
  return field;
}

glm::vec4 FromField(const FieldColor &field) noexcept {
  const f32 hue = std::clamp(field.position.x, 0.0f, 1.0f) * 6.0f;
  const f32 saturation = 1.0f - std::clamp(field.position.y, 0.0f, 1.0f);
  // Each channel falls and rises along the hue, a third apart from the others.
  const auto channel = [&](f32 offset) {
    const f32 at = std::fmod(offset + hue, 6.0f);
    const f32 lack = std::clamp(std::min(at, 4.0f - at), 0.0f, 1.0f);
    return std::clamp(field.brightness, 0.0f, 1.0f) * (1.0f - saturation * lack);
  };
  return {channel(5.0f), channel(3.0f), channel(1.0f), 1.0f};
}

void AddStop(ThemeGradient &gradient) noexcept {
  if (gradient.count == 2u) {
    gradient.stops[2] = gradient.stops[1];
    gradient.stops[1] = glm::mix(gradient.stops[0], gradient.stops[2], 0.5f);
    gradient.count = 3u;
  }
}

void RemoveStop(ThemeGradient &gradient, u32 stop) noexcept {
  if (gradient.count == 3u && stop < 3u) {
    for (u32 i = stop; i < 2u; ++i) {
      gradient.stops[i] = gradient.stops[i + 1u];
    }
    gradient.stops[2] = {};
    gradient.count = 2u;
  }
}

f32 Contrast(const glm::vec4 &a, const glm::vec4 &b) noexcept {
  const auto luminance = [](const glm::vec4 &color) {
    const auto linear = [](f32 channel) {
      return channel <= 0.04045f ? channel / 12.92f : std::pow((channel + 0.055f) / 1.055f, 2.4f);
    };
    return 0.2126f * linear(color.r) + 0.7152f * linear(color.g) + 0.0722f * linear(color.b);
  };
  const f32 first = luminance(a) + 0.05f;
  const f32 second = luminance(b) + 0.05f;
  return std::max(first, second) / std::min(first, second);
}

f32 WorstTextContrast(const ThemeTokens &tokens) noexcept {
  const glm::vec4 &surface = tokens.glass_overlays.surface;
  f32 worst = 21.0f;
  for (u32 i = 0u; i < tokens.backdrop.gradient.count; ++i) {
    const glm::vec4 behind = glm::mix(tokens.backdrop.gradient.stops[i], surface, surface.a);
    worst = std::min({worst, Contrast(tokens.colors.text_primary, behind),
                      Contrast(tokens.colors.text_muted, behind)});
  }
  return worst;
}

} // namespace mosaic::editor
