#pragma once

#include <imgui.h>

#include <mosaic/base/defines.hpp>

#include "modules/editor_theme/theme_tokens.hpp"

namespace mosaic::editor {

/// The sizes of text, times the theme's base size.
inline constexpr f32 kSmallText = 0.85f; ///< Captions, badges and marks.
inline constexpr f32 kTitleText = 1.2f;  ///< The title of a card or a page.
inline constexpr f32 kLargeText = 1.6f;  ///< The one value a page is about.
inline constexpr f32 kSymbolText = 3.0f; ///< An icon that stands for missing content.

/// Follow with ImGui::PopFont. A null font keeps the current one.
void PushTextSize(f32 size, ImFont *font = nullptr);

/// What a panel shows where it has no content yet: an icon, a title, what to do about it, and
/// optionally the button that does it. Centered in the room that is left, a bit above the middle;
/// `below` is how much of it the caller needs for more of its own. Returns whether the button was
/// pressed.
bool EmptyState(const ThemeTokens &theme, const char *icon, const char *title, const char *hint,
                const char *action = nullptr, f32 below = 0.0f);

/// A line in the warning color, wrapped to the width that is left.
void WarningNote(const ThemeTokens &theme, const char *text);

} // namespace mosaic::editor
