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
inline constexpr f32 kSelectSpeed = 24.0f;
inline constexpr f32 kOverlaySpeed = 15.0f;
inline constexpr f32 kLeaveSpeed = 24.0f;
inline constexpr f32 kSlideSpeed = 14.0f;

/// Every animation of the interface ends at once while motion is reduced. Set it every frame.
void SetReducedMotion(bool reduced) noexcept;
[[nodiscard]] bool ReducedMotion() noexcept;

/// The time an animation moves on by in this frame: that of ImGui, at most 50 ms so that a hitch
/// does not skip one, or long enough to end any while motion is reduced.
[[nodiscard]] f32 MotionDelta() noexcept;

/// Frame-rate-independent exponential smoothing toward `target`.
[[nodiscard]] f32 Damp(f32 current, f32 target, f32 speed, f32 dt) noexcept;

/// Smooth deceleration on [0, 1].
[[nodiscard]] f32 EaseOutCubic(f32 t) noexcept;

/// Per-widget animated float keyed by an ImGuiID.
/// When `initial >= 0`, an ID that was not there in the last frame starts at `initial`, for things
/// that enter;
/// otherwise it starts already settled at `target` (ideal for hover/active states).
[[nodiscard]] f32 AnimFloat(ImGuiID id, f32 target, f32 speed = kHoverSpeed,
                            f32 initial = -1.0f) noexcept;

/// How far a widget is hovered, held down or selected, 0 to 1. One item can have all three.
[[nodiscard]] f32 HoverFade(ImGuiID id, bool hovered) noexcept;
[[nodiscard]] f32 PressFade(ImGuiID id, bool pressed) noexcept;
[[nodiscard]] f32 SelectFade(ImGuiID id, bool selected) noexcept;

/// How far something that comes and goes is there, 0 to 1 and eased. It leaves faster than it
/// comes. Call every frame while it is `shown`, and after that until it returns 0; then it is new
/// again.
[[nodiscard]] f32 Presence(ImGuiID id, bool shown) noexcept;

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
