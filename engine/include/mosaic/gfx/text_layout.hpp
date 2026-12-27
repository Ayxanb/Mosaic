#pragma once

#include <cstddef>
#include <string_view>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/export.hpp>
#include <mosaic/gfx/font_atlas.hpp>

namespace mosaic::gfx::text {

enum class TextAlign : u8 {
  Left = 0u,
  Center = 1u,
  Right = 2u,
};

enum class TextWrap : u8 {
  None = 0u,
  Word = 1u,
  Char = 2u,
};

/// Configuration for Unicode text shaping and layout.
struct TextLayoutConfig {
  f32 pixel_size = 16.0f;
  f32 dpi_scale = 1.0f;
  /// Maximum line width in logical pixels (<= 0 disables wrapping/truncation width limit).
  f32 max_width = 0.0f;
  f32 line_height_scale = 1.0f;
  TextAlign align = TextAlign::Left;
  TextWrap wrap = TextWrap::None;
  /// When true and max_width > 0, truncates overflowing text with "...".
  bool ellipsis = false;
  /// Optional line limit (0 = unlimited).
  u32 max_lines = 0u;
};

/// One laid-out glyph quad in local layout coordinates (origin top-left).
struct GlyphPlacement {
  u32 codepoint = 0u;
  u32 byte_offset = 0u;
  u32 byte_length = 0u;
  u32 page_index = 0u;
  f32 x = 0.0f;
  f32 y = 0.0f;
  f32 w = 0.0f;
  f32 h = 0.0f;
  f32 u0 = 0.0f;
  f32 v0 = 0.0f;
  f32 u1 = 0.0f;
  f32 v1 = 0.0f;
  f32 pen_x = 0.0f;
  f32 advance = 0.0f;
  u32 line_index = 0u;
  bool has_bitmap = false;
  bool is_sdf = false;
};

/// Per-line summary metrics for alignment, hit-testing, and caret placement.
struct LineMetrics {
  u32 first_glyph = 0u;
  u32 glyph_count = 0u;
  u32 byte_start = 0u;
  u32 byte_end = 0u;
  f32 x_offset = 0.0f;
  f32 baseline_y = 0.0f;
  f32 width = 0.0f;
};

/// Complete result of LayoutText.
struct TextLayout {
  std::vector<GlyphPlacement> glyphs{};
  std::vector<LineMetrics> lines{};
  f32 width = 0.0f;
  f32 height = 0.0f;
  f32 ascent = 0.0f;
  f32 descent = 0.0f;
  f32 line_height = 0.0f;
};

/// Caret rectangle in local layout coordinates for a byte offset.
struct CaretVisual {
  f32 x = 0.0f;
  f32 y = 0.0f;
  f32 height = 0.0f;
  u32 line_index = 0u;
};

/// Decodes one UTF-8 codepoint starting at byte_index and advances byte_index.
/// Invalid or truncated byte sequences yield U+FFFD and advance by one byte.
/// Returns false only when byte_index >= utf8.size().
[[nodiscard]] MOSAIC_GFX_API bool DecodeUtf8Next(std::string_view utf8, size_t &byte_index,
                                                 u32 &out_codepoint) noexcept;

/// Decodes an entire UTF-8 string into Unicode codepoints.
[[nodiscard]] MOSAIC_GFX_API std::vector<u32> DecodeUtf8(std::string_view utf8);

/// Lays out UTF-8 text using atlas, resolving glyphs on demand and applying kerning, wrapping,
/// ellipsis truncation, and alignment.
[[nodiscard]] MOSAIC_GFX_API TextLayout LayoutText(FontAtlas &atlas, std::string_view utf8,
                                                   const TextLayoutConfig &cfg = {});

/// Returns the closest UTF-8 byte offset in the source string for a local (x, y) hit point.
[[nodiscard]] MOSAIC_GFX_API u32 HitTestByteOffset(const TextLayout &layout, f32 local_x,
                                                   f32 local_y) noexcept;

/// Returns the caret position and line height for a UTF-8 byte offset.
[[nodiscard]] MOSAIC_GFX_API CaretVisual CaretForByteOffset(const TextLayout &layout,
                                                            u32 byte_offset) noexcept;

} // namespace mosaic::gfx::text
