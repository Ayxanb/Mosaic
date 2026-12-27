#pragma once

#include <string_view>

#include <glm/vec4.hpp>
#include <imgui.h>

#include <mosaic/base/defines.hpp>

#include "modules/editor_theme/theme_tokens.hpp"

namespace mosaic::editor {

/// Standard motion speeds for frame-rate-independent exponential damping.
inline constexpr f32 kHoverSpeed = 18.0f;
inline constexpr f32 kPressSpeed = 28.0f;
inline constexpr f32 kSelectSpeed = 16.0f;
inline constexpr f32 kOverlaySpeed = 15.0f;
inline constexpr f32 kSlideSpeed = 14.0f;

/// Critically damped spring for smooth physical motion (panels, drawers, gliding indicators).
struct UiSpring {
  f32 value = 0.0f;
  f32 velocity = 0.0f;
  f32 stiffness = 300.0f;
  f32 damping = 34.6f;

  static constexpr UiSpring Snappy(f32 initial = 0.0f) noexcept {
    return {initial, 0.0f, 420.0f, 41.0f};
  }
  static constexpr UiSpring Smooth(f32 initial = 0.0f) noexcept {
    return {initial, 0.0f, 260.0f, 32.2f};
  }
  static constexpr UiSpring Gentle(f32 initial = 0.0f) noexcept {
    return {initial, 0.0f, 180.0f, 26.8f};
  }

  void Snap(f32 target) noexcept {
    value = target;
    velocity = 0.0f;
  }

  [[nodiscard]] bool Settled(f32 target) const noexcept;
  f32 Step(f32 target, f32 dt) noexcept;
};

/// Current ImGui frame delta time, clamped to 50 ms so hitches never explode animations.
[[nodiscard]] f32 SafeDeltaTime() noexcept;

/// Frame-rate-independent exponential smoothing toward `target`.
[[nodiscard]] f32 Damp(f32 current, f32 target, f32 speed, f32 dt) noexcept;

/// Smooth deceleration easing curves on [0, 1].
[[nodiscard]] f32 EaseOutCubic(f32 t) noexcept;
[[nodiscard]] f32 EaseOutQuart(f32 t) noexcept;

/// Per-widget animated float keyed by an ImGuiID.
/// When `initial >= 0`, a newly seen ID starts at `initial` (ideal for entrance transitions);
/// otherwise it starts already settled at `target` (ideal for hover/active states).
[[nodiscard]] f32 AnimFloat(ImGuiID id, f32 target, f32 speed = kHoverSpeed,
                            f32 initial = -1.0f) noexcept;

/// Resets a previously tracked per-widget animated float (e.g. when an overlay closes).
void ResetAnimFloat(ImGuiID id, f32 value = 0.0f) noexcept;

/// Color interpolation and theme-aware veil helpers.
[[nodiscard]] ImVec4 LerpColor(const ImVec4 &a, const ImVec4 &b, f32 t) noexcept;
[[nodiscard]] ImVec4 LerpColor(const glm::vec4 &a, const glm::vec4 &b, f32 t) noexcept;
[[nodiscard]] ImVec4 VeilColor(const ThemeTokens &tokens, f32 alpha) noexcept;
[[nodiscard]] ImVec4 WithAlpha(const glm::vec4 &color, f32 alpha) noexcept;
[[nodiscard]] ImU32 WithAlphaU32(const glm::vec4 &color, f32 alpha) noexcept;
[[nodiscard]] ImU32 MultiplyAlpha(ImU32 color, f32 alpha_mul) noexcept;

/// Draws a compact rounded keycap shortcut pill right-aligned to `right_center` and returns its
/// rendered width in pixels.
f32 DrawKeycapBadge(ImDrawList &draw_list, ImVec2 right_center, std::string_view text,
                    const ThemeTokens &tokens, f32 scale, f32 alpha = 1.0f);

/// Draws an animated vertical accent indicator on the left edge of a selected row.
void DrawSelectionAccentBar(ImDrawList &draw_list, ImVec2 row_min, ImVec2 row_max,
                            const ThemeTokens &tokens, f32 t, f32 scale);

/// Draws subtle vertical indentation guide lines for nested tree rows (`depth > 0`).
void DrawTreeIndentGuides(ImDrawList &draw_list, f32 base_x, f32 indent_step, u32 depth,
                          f32 row_top, f32 row_bottom, const ThemeTokens &tokens);

} // namespace mosaic::editor
