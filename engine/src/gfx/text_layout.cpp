#include <mosaic/gfx/text_layout.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

namespace mosaic::gfx::text {

namespace {

constexpr u32 kReplacementChar = 0xFFFDu;

struct DecodedChar {
  u32 cp = 0u;
  u32 byte_offset = 0u;
  u32 byte_length = 0u;
};

[[nodiscard]] bool IsWhitespace(u32 cp) noexcept {
  return cp == ' ' || cp == '\t';
}

void ApplyAlignmentAndFinalize(TextLayout &layout, const TextLayoutConfig &cfg) {
  f32 max_line_w = 0.0f;
  for (const LineMetrics &ln : layout.lines) {
    max_line_w = std::max(max_line_w, ln.width);
  }
  const f32 align_box_w = (cfg.max_width > 0.0f) ? cfg.max_width : max_line_w;

  for (LineMetrics &ln : layout.lines) {
    f32 x_off = 0.0f;
    if (cfg.align == TextAlign::Center) {
      x_off = std::max(0.0f, (align_box_w - ln.width) * 0.5f);
    } else if (cfg.align == TextAlign::Right) {
      x_off = std::max(0.0f, align_box_w - ln.width);
    }
    ln.x_offset = x_off;
    if (x_off != 0.0f) {
      for (u32 i = ln.first_glyph; i < ln.first_glyph + ln.glyph_count; ++i) {
        layout.glyphs[i].x += x_off;
        layout.glyphs[i].pen_x += x_off;
      }
    }
  }

  layout.width = max_line_w;
  layout.height = static_cast<f32>(layout.lines.size()) * layout.line_height;
}

} /* namespace */

bool DecodeUtf8Next(std::string_view utf8, size_t &byte_index, u32 &out_codepoint) noexcept {
  if (byte_index >= utf8.size()) {
    return false;
  }
  const u8 b0 = static_cast<u8>(utf8[byte_index]);
  if (b0 < 0x80u) {
    out_codepoint = b0;
    byte_index += 1u;
    return true;
  }
  if ((b0 & 0xE0u) == 0xC0u) {
    if (byte_index + 1u < utf8.size()) {
      const u8 b1 = static_cast<u8>(utf8[byte_index + 1u]);
      if ((b1 & 0xC0u) == 0x80u) {
        const u32 cp = ((static_cast<u32>(b0 & 0x1Fu) << 6u) | static_cast<u32>(b1 & 0x3Fu));
        if (cp >= 0x80u) {
          out_codepoint = cp;
          byte_index += 2u;
          return true;
        }
      }
    }
    out_codepoint = kReplacementChar;
    byte_index += 1u;
    return true;
  }
  if ((b0 & 0xF0u) == 0xE0u) {
    if (byte_index + 2u < utf8.size()) {
      const u8 b1 = static_cast<u8>(utf8[byte_index + 1u]);
      const u8 b2 = static_cast<u8>(utf8[byte_index + 2u]);
      if ((b1 & 0xC0u) == 0x80u && (b2 & 0xC0u) == 0x80u) {
        const u32 cp = (static_cast<u32>(b0 & 0x0Fu) << 12u) |
                       (static_cast<u32>(b1 & 0x3Fu) << 6u) | static_cast<u32>(b2 & 0x3Fu);
        if (cp >= 0x800u && !(cp >= 0xD800u && cp <= 0xDFFFu)) {
          out_codepoint = cp;
          byte_index += 3u;
          return true;
        }
      }
    }
    out_codepoint = kReplacementChar;
    byte_index += 1u;
    return true;
  }
  if ((b0 & 0xF8u) == 0xF0u) {
    if (byte_index + 3u < utf8.size()) {
      const u8 b1 = static_cast<u8>(utf8[byte_index + 1u]);
      const u8 b2 = static_cast<u8>(utf8[byte_index + 2u]);
      const u8 b3 = static_cast<u8>(utf8[byte_index + 3u]);
      if ((b1 & 0xC0u) == 0x80u && (b2 & 0xC0u) == 0x80u && (b3 & 0xC0u) == 0x80u) {
        const u32 cp = (static_cast<u32>(b0 & 0x07u) << 18u) |
                       (static_cast<u32>(b1 & 0x3Fu) << 12u) |
                       (static_cast<u32>(b2 & 0x3Fu) << 6u) | static_cast<u32>(b3 & 0x3Fu);
        if (cp >= 0x10000u && cp <= 0x10FFFFu) {
          out_codepoint = cp;
          byte_index += 4u;
          return true;
        }
      }
    }
    out_codepoint = kReplacementChar;
    byte_index += 1u;
    return true;
  }
  out_codepoint = kReplacementChar;
  byte_index += 1u;
  return true;
}

std::vector<u32> DecodeUtf8(std::string_view utf8) {
  std::vector<u32> out;
  out.reserve(utf8.size());
  size_t idx = 0u;
  u32 cp = 0u;
  while (DecodeUtf8Next(utf8, idx, cp)) {
    out.push_back(cp);
  }
  return out;
}

TextLayout LayoutText(FontAtlas &atlas, std::string_view utf8, const TextLayoutConfig &cfg) {
  TextLayout layout{};
  const FontMetrics fm = atlas.Metrics(cfg.pixel_size, cfg.dpi_scale);
  layout.ascent = fm.ascent;
  layout.descent = fm.descent;
  layout.line_height = std::max(1.0f, fm.line_height * std::max(0.25f, cfg.line_height_scale));

  std::vector<DecodedChar> chars;
  chars.reserve(utf8.size());
  size_t idx = 0u;
  u32 cp = 0u;
  while (idx < utf8.size()) {
    const size_t start = idx;
    if (!DecodeUtf8Next(utf8, idx, cp)) {
      break;
    }
    if (cp == '\r' && idx < utf8.size() && utf8[idx] == '\n') {
      idx += 1u;
      chars.push_back(DecodedChar{
          .cp = '\n',
          .byte_offset = static_cast<u32>(start),
          .byte_length = static_cast<u32>(idx - start),
      });
    } else {
      chars.push_back(DecodedChar{
          .cp = cp,
          .byte_offset = static_cast<u32>(start),
          .byte_length = static_cast<u32>(idx - start),
      });
    }
  }

  auto emit_line = [&](const std::vector<DecodedChar> &line_chars, u32 line_index, u32 byte_start,
                       u32 byte_end, bool append_ellipsis) {
    LineMetrics lm{};
    lm.first_glyph = static_cast<u32>(layout.glyphs.size());
    lm.byte_start = byte_start;
    lm.byte_end = byte_end;
    lm.baseline_y = static_cast<f32>(line_index) * layout.line_height + layout.ascent;

    f32 pen_x = 0.0f;
    u32 prev_cp = 0u;

    auto push_cp = [&](u32 codepoint, u32 b_off, u32 b_len) {
      if (prev_cp != 0u) {
        pen_x += atlas.Kerning(prev_cp, codepoint, cfg.pixel_size, cfg.dpi_scale);
      }
      const GlyphEntry *g = atlas.ResolveGlyph(codepoint, cfg.pixel_size, cfg.dpi_scale);
      const f32 adv = (g != nullptr) ? g->advance : cfg.pixel_size * 0.5f;
      GlyphPlacement gp{};
      gp.codepoint = codepoint;
      gp.byte_offset = b_off;
      gp.byte_length = b_len;
      gp.pen_x = pen_x;
      gp.advance = adv;
      gp.line_index = line_index;
      if (g != nullptr && g->has_bitmap) {
        gp.page_index = g->page_index;
        gp.x = pen_x + g->bearing_x;
        gp.y = lm.baseline_y + g->bearing_y;
        gp.w = g->logical_width;
        gp.h = g->logical_height;
        gp.u0 = g->u0;
        gp.v0 = g->v0;
        gp.u1 = g->u1;
        gp.v1 = g->v1;
        gp.has_bitmap = true;
        gp.is_sdf = g->is_sdf;
      } else {
        gp.x = pen_x;
        gp.y = lm.baseline_y - layout.ascent;
      }
      layout.glyphs.push_back(gp);
      pen_x += adv;
      prev_cp = codepoint;
    };

    if (append_ellipsis && cfg.max_width > 0.0f) {
      const GlyphEntry *dot = atlas.ResolveGlyph('.', cfg.pixel_size, cfg.dpi_scale);
      const f32 dot_adv = (dot != nullptr) ? dot->advance : cfg.pixel_size * 0.3f;
      const f32 ell_w = dot_adv * 3.0f;
      const f32 limit = std::max(0.0f, cfg.max_width - ell_w);
      for (const DecodedChar &dc : line_chars) {
        const f32 kern =
            (prev_cp != 0u) ? atlas.Kerning(prev_cp, dc.cp, cfg.pixel_size, cfg.dpi_scale) : 0.0f;
        const GlyphEntry *g = atlas.ResolveGlyph(dc.cp, cfg.pixel_size, cfg.dpi_scale);
        const f32 adv = (g != nullptr) ? g->advance : cfg.pixel_size * 0.5f;
        if (pen_x + kern + adv > limit && !layout.glyphs.empty() &&
            layout.glyphs.size() > lm.first_glyph) {
          break;
        }
        push_cp(dc.cp, dc.byte_offset, dc.byte_length);
      }
      const u32 ell_off = byte_end;
      push_cp('.', ell_off, 0u);
      push_cp('.', ell_off, 0u);
      push_cp('.', ell_off, 0u);
    } else {
      for (const DecodedChar &dc : line_chars) {
        push_cp(dc.cp, dc.byte_offset, dc.byte_length);
      }
    }

    lm.glyph_count = static_cast<u32>(layout.glyphs.size()) - lm.first_glyph;
    lm.width = pen_x;
    layout.lines.push_back(lm);
  };

  if (chars.empty()) {
    layout.lines.push_back(LineMetrics{
        .first_glyph = 0u,
        .glyph_count = 0u,
        .byte_start = 0u,
        .byte_end = 0u,
        .x_offset = 0.0f,
        .baseline_y = layout.ascent,
        .width = 0.0f,
    });
    layout.width = 0.0f;
    layout.height = layout.line_height;
    return layout;
  }

  const bool can_wrap = (cfg.wrap != TextWrap::None && cfg.max_width > 0.0f);
  std::vector<DecodedChar> cur_line;
  f32 cur_w = 0.0f;
  u32 prev_cp = 0u;
  u32 cur_byte_start = chars.front().byte_offset;
  bool truncated = false;

  for (size_t i = 0u; i < chars.size(); ++i) {
    const DecodedChar &dc = chars[i];
    if (dc.cp == '\n') {
      const bool at_max_lines =
          (cfg.max_lines > 0u && layout.lines.size() + 1u >= cfg.max_lines);
      const bool has_more = (i + 1u < chars.size());
      emit_line(cur_line, static_cast<u32>(layout.lines.size()), cur_byte_start, dc.byte_offset,
                at_max_lines && has_more && cfg.ellipsis);
      cur_line.clear();
      cur_w = 0.0f;
      prev_cp = 0u;
      cur_byte_start = dc.byte_offset + dc.byte_length;
      if (at_max_lines) {
        truncated = true;
        break;
      }
      continue;
    }

    const f32 kern =
        (prev_cp != 0u) ? atlas.Kerning(prev_cp, dc.cp, cfg.pixel_size, cfg.dpi_scale) : 0.0f;
    const GlyphEntry *g = atlas.ResolveGlyph(dc.cp, cfg.pixel_size, cfg.dpi_scale);
    const f32 adv = (g != nullptr) ? g->advance : cfg.pixel_size * 0.5f;

    if (can_wrap && !cur_line.empty() && cur_w + kern + adv > cfg.max_width) {
      const bool at_max_lines =
          (cfg.max_lines > 0u && layout.lines.size() + 1u >= cfg.max_lines);
      if (at_max_lines) {
        emit_line(cur_line, static_cast<u32>(layout.lines.size()), cur_byte_start,
                  dc.byte_offset, cfg.ellipsis);
        cur_line.clear();
        truncated = true;
        break;
      }

      if (cfg.wrap == TextWrap::Word) {
        size_t break_pos = cur_line.size();
        for (size_t k = cur_line.size(); k > 0u; --k) {
          if (IsWhitespace(cur_line[k - 1u].cp)) {
            break_pos = k;
            break;
          }
        }
        if (break_pos < cur_line.size()) {
          std::vector<DecodedChar> head(cur_line.begin(),
                                        cur_line.begin() + static_cast<ptrdiff_t>(break_pos));
          std::vector<DecodedChar> tail(cur_line.begin() + static_cast<ptrdiff_t>(break_pos),
                                        cur_line.end());
          while (!head.empty() && IsWhitespace(head.back().cp)) {
            head.pop_back();
          }
          const u32 head_end = tail.front().byte_offset;
          emit_line(head, static_cast<u32>(layout.lines.size()), cur_byte_start, head_end, false);
          cur_line = std::move(tail);
          cur_byte_start = cur_line.front().byte_offset;
          cur_w = 0.0f;
          prev_cp = 0u;
          for (const DecodedChar &tc : cur_line) {
            if (prev_cp != 0u) {
              cur_w += atlas.Kerning(prev_cp, tc.cp, cfg.pixel_size, cfg.dpi_scale);
            }
            const GlyphEntry *tg = atlas.ResolveGlyph(tc.cp, cfg.pixel_size, cfg.dpi_scale);
            cur_w += (tg != nullptr) ? tg->advance : cfg.pixel_size * 0.5f;
            prev_cp = tc.cp;
          }
          const f32 new_kern =
              (prev_cp != 0u) ? atlas.Kerning(prev_cp, dc.cp, cfg.pixel_size, cfg.dpi_scale)
                              : 0.0f;
          cur_line.push_back(dc);
          cur_w += new_kern + adv;
          prev_cp = dc.cp;
          continue;
        }
      }

      emit_line(cur_line, static_cast<u32>(layout.lines.size()), cur_byte_start, dc.byte_offset,
                false);
      cur_line.clear();
      cur_w = 0.0f;
      prev_cp = 0u;
      cur_byte_start = dc.byte_offset;
      if (cfg.wrap == TextWrap::Word && IsWhitespace(dc.cp)) {
        cur_byte_start = dc.byte_offset + dc.byte_length;
        continue;
      }
      cur_line.push_back(dc);
      cur_w = adv;
      prev_cp = dc.cp;
      continue;
    }

    cur_line.push_back(dc);
    cur_w += kern + adv;
    prev_cp = dc.cp;
  }

  if (!truncated && (!cur_line.empty() || (!chars.empty() && chars.back().cp == '\n'))) {
    const u32 line_end = static_cast<u32>(utf8.size());
    const bool overflow_single =
        (!can_wrap && cfg.ellipsis && cfg.max_width > 0.0f && cur_w > cfg.max_width);
    emit_line(cur_line, static_cast<u32>(layout.lines.size()), cur_byte_start, line_end,
              overflow_single);
  }

  ApplyAlignmentAndFinalize(layout, cfg);
  return layout;
}

u32 HitTestByteOffset(const TextLayout &layout, f32 local_x, f32 local_y) noexcept {
  if (layout.lines.empty()) {
    return 0u;
  }
  const f32 lh = std::max(1.0f, layout.line_height);
  const i32 raw_line = static_cast<i32>(std::floor(local_y / lh));
  const u32 line_idx =
      static_cast<u32>(std::clamp(raw_line, 0, static_cast<i32>(layout.lines.size()) - 1));
  const LineMetrics &ln = layout.lines[line_idx];
  if (ln.glyph_count == 0u) {
    return ln.byte_start;
  }

  for (u32 i = ln.first_glyph; i < ln.first_glyph + ln.glyph_count; ++i) {
    const GlyphPlacement &gp = layout.glyphs[i];
    const f32 mid = gp.pen_x + gp.advance * 0.5f;
    if (local_x < mid) {
      return gp.byte_offset;
    }
  }
  return ln.byte_end;
}

CaretVisual CaretForByteOffset(const TextLayout &layout, u32 byte_offset) noexcept {
  if (layout.lines.empty()) {
    return CaretVisual{.x = 0.0f, .y = 0.0f, .height = layout.line_height, .line_index = 0u};
  }
  for (u32 li = 0u; li < layout.lines.size(); ++li) {
    const LineMetrics &ln = layout.lines[li];
    const bool is_last = (li + 1u == layout.lines.size());
    if (byte_offset < ln.byte_end || (is_last && byte_offset >= ln.byte_start) ||
        (byte_offset == ln.byte_end && ln.glyph_count == 0u)) {
      f32 x = ln.x_offset;
      for (u32 i = ln.first_glyph; i < ln.first_glyph + ln.glyph_count; ++i) {
        const GlyphPlacement &gp = layout.glyphs[i];
        if (byte_offset <= gp.byte_offset) {
          x = gp.pen_x;
          return CaretVisual{
              .x = x,
              .y = static_cast<f32>(li) * layout.line_height,
              .height = layout.line_height,
              .line_index = li,
          };
        }
        x = gp.pen_x + gp.advance;
      }
      return CaretVisual{
          .x = x,
          .y = static_cast<f32>(li) * layout.line_height,
          .height = layout.line_height,
          .line_index = li,
      };
    }
  }
  const u32 last = static_cast<u32>(layout.lines.size()) - 1u;
  const LineMetrics &ln = layout.lines[last];
  return CaretVisual{
      .x = ln.x_offset + ln.width,
      .y = static_cast<f32>(last) * layout.line_height,
      .height = layout.line_height,
      .line_index = last,
  };
}

} /* namespace mosaic::gfx::text */
