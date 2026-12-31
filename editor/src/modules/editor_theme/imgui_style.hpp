#pragma once

#include <cmath>

#include <imgui.h>
#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>

#include "modules/editor_theme/theme_tokens.hpp"

namespace mosaic {
class Assets;
} // namespace mosaic

namespace mosaic::editor {

/// Fonts of the current ImGui context; each has the icon font merged in.
struct EditorFonts {
  ImFont *ui = nullptr;
  ImFont *ui_bold = nullptr;
  ImFont *mono = nullptr;
};

/// Adds the theme's fonts to the current context's atlas and makes `ui` the default. The atlas owns
/// copies of the font data.
[[nodiscard]] Result<EditorFonts> LoadEditorFonts(const Assets &assets,
                                                  const ThemeTokens::Typography &typography);

/// Sets every size and color of the current context's style from the tokens, at `ui_scale`.
void ApplyEditorStyle(const ThemeTokens &tokens, f32 ui_scale);

/// A length given at a UI scale of 1, in whole pixels of the current context's scale.
[[nodiscard]] inline f32 Px(f32 at_scale_one) noexcept {
  return std::round(at_scale_one * ImGui::GetStyle().FontScaleMain);
}

/// Draws the frosted card behind a floating window: blurred content, tinted surface and hairline
/// border. Call first inside a window that has no background of its own.
void DrawGlassSurface(ImDrawList &draw_list, ImVec2 min, ImVec2 max, f32 rounding,
                      const ThemeTokens &tokens, f32 alpha = 1.0f);

[[nodiscard]] ImU32 ToImU32(const glm::vec4 &color) noexcept;
[[nodiscard]] ImVec4 ToImVec4(const glm::vec4 &color) noexcept;

} // namespace mosaic::editor
