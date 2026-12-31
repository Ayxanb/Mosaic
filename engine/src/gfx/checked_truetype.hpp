#pragma once

/* stb_truetype and the checks it leaves to its caller. It follows the offsets in a font without
   knowing the size of the file, so CheckFont must accept a font before InitFont, and CheckGlyph a
   glyph before its outline is used. Private to font_atlas.cpp. */

#include <algorithm>
#include <cmath>
#include <cstring>
#include <span>
#include <string>
#include <string_view>

#include <mosaic/base/error.hpp>

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wconversion"
#pragma clang diagnostic ignored "-Wsign-conversion"
#pragma clang diagnostic ignored "-Wunused-function"
#pragma clang diagnostic ignored "-Wdouble-promotion"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"
#pragma GCC diagnostic ignored "-Wsign-conversion"
#pragma GCC diagnostic ignored "-Wunused-function"
#endif

/* The library asserts on malformed outlines that it handles right after the assert. */
#define STBTT_assert(x) ((void)sizeof(x))
#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include <imstb_truetype.h>

#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

namespace mosaic::gfx::truetype {

/* Zeros that must follow the font in memory. Everything the library reaches through 16-bit counts
   and offsets from the start of a table ends within this distance, so only the starts of tables and
   the 32-bit counts and offsets need a check. */
inline constexpr size_t kPaddingBytes = 1024u * 1024u;
inline constexpr size_t kMaxFontBytes = 256u * 1024u * 1024u;
/* Points and components of a glyph with its components expanded, or operators of a CFF one. */
inline constexpr u32 kMaxGlyphCost = 65'536u;
inline constexpr u32 kMaxComponentDepth = 8u;
inline constexpr u32 kMaxKerningSubtables = 16'384u;

/* Big-endian reads. The caller has checked `at`, or it lies in the padding. */
[[nodiscard]] inline u32 U16(const u8 *data, size_t at) {
  return (static_cast<u32>(data[at]) << 8u) | data[at + 1u];
}
[[nodiscard]] inline u32 U32(const u8 *data, size_t at) {
  return (U16(data, at) << 16u) | U16(data, at + 2u);
}

[[nodiscard]] inline std::unexpected<Error> BadFont(const char *problem) {
  return std::unexpected(Error{ErrorCategory::ParseFailure, std::string("Font has ") + problem});
}

struct Table {
  size_t offset = 0u; /* 0 when the font has no such table */
  size_t length = 0u;
};

/* Where the CFF INDEX at `at` ends, or 0 when it does not fit in the table. */
[[nodiscard]] inline size_t CffIndexEnd(std::span<const u8> cff, size_t at) {
  if (at > cff.size() || cff.size() - at < 2u)
    return 0u;
  const size_t count = U16(cff.data(), at);
  if (count == 0u)
    return at + 2u;
  if (cff.size() - at < 3u)
    return 0u;
  const size_t offset_size = cff[at + 2u];
  const size_t data_start = at + 3u + (count + 1u) * offset_size;
  if (offset_size < 1u || offset_size > 4u || data_start > cff.size())
    return 0u;
  size_t end = 0u;
  for (size_t i = data_start - offset_size; i < data_start; ++i)
    end = (end << 8u) | cff[i];
  return end >= 1u && end - 1u <= cff.size() - data_start ? data_start + end - 1u : 0u;
}

/* Follows what stbtt_InitFont reads from a CFF table, for which it assumes a size of 512 MiB. */
[[nodiscard]] inline bool CheckCff(std::span<const u8> cff) {
  if (cff.size() < 4u)
    return false;
  const size_t names_end = CffIndexEnd(cff, cff[2]);
  const size_t dicts_end = names_end ? CffIndexEnd(cff, names_end) : 0u;
  const size_t strings_end = dicts_end ? CffIndexEnd(cff, dicts_end) : 0u;
  if (!strings_end || !CffIndexEnd(cff, strings_end))
    return false;

  const stbtt__buf table = stbtt__new_buf(cff.data(), cff.size());
  const stbtt__buf dicts = stbtt__buf_range(&table, static_cast<int>(names_end),
                                            static_cast<int>(dicts_end - names_end));
  stbtt__buf dict = stbtt__cff_index_get(dicts, 0);
  u32 charstrings = 0u, font_dicts = 0u, font_select = 0u;
  u32 private_dict[2] = {0u, 0u}; /* size, offset */
  stbtt__dict_get_ints(&dict, 17, 1, &charstrings);
  stbtt__dict_get_ints(&dict, 0x100 | 36, 1, &font_dicts);
  stbtt__dict_get_ints(&dict, 0x100 | 37, 1, &font_select);
  stbtt__dict_get_ints(&dict, 18, 2, private_dict);
  if (!CffIndexEnd(cff, charstrings) || (font_dicts && !CffIndexEnd(cff, font_dicts)) ||
      font_select > cff.size())
    return false;
  if (!private_dict[0] || !private_dict[1])
    return true;
  if (private_dict[1] > cff.size() || private_dict[0] > cff.size() - private_dict[1])
    return false;
  stbtt__buf values = stbtt__buf_range(&table, static_cast<int>(private_dict[1]),
                                       static_cast<int>(private_dict[0]));
  u32 subroutines = 0u;
  stbtt__dict_get_ints(&values, 19, 1, &subroutines);
  return !subroutines || CffIndexEnd(cff, static_cast<size_t>(private_dict[1]) + subroutines) != 0u;
}

/* Class pairs are the one kerning structure whose size is a product of two counts. */
[[nodiscard]] inline bool CheckKerning(std::span<const u8> font, size_t gpos) {
  const u8 *data = font.data();
  if (U16(data, gpos) != 1u || U16(data, gpos + 2u) != 0u)
    return true;
  const size_t lookups = gpos + U16(data, gpos + 8u);
  const u32 lookup_count = U16(data, lookups);
  u32 visited = 0u;
  for (u32 i = 0u; i < lookup_count; ++i) {
    const size_t lookup = lookups + U16(data, lookups + 2u + 2u * i);
    if (U16(data, lookup) != 2u)
      continue;
    const u32 subtable_count = U16(data, lookup + 4u);
    visited += subtable_count;
    if (visited > kMaxKerningSubtables)
      return false;
    for (u32 s = 0u; s < subtable_count; ++s) {
      const size_t subtable = lookup + U16(data, lookup + 6u + 2u * s);
      if (U16(data, subtable) != 2u)
        continue;
      const u64 pairs = static_cast<u64>(U16(data, subtable + 12u)) * U16(data, subtable + 14u);
      if (subtable > font.size() || pairs * 2u > font.size() - subtable)
        return false;
    }
  }
  return true;
}

/* Whether the library can open `font`. kPaddingBytes zeros must follow the span. */
[[nodiscard]] inline VoidResult CheckFont(std::span<const u8> font, size_t font_start) {
  const u8 *data = font.data();
  if (font_start >= font.size() ||
      12u + 16u * static_cast<size_t>(U16(data, font_start + 4u)) > font.size() - font_start)
    return BadFont("a table directory that does not fit in the file");
  const auto find = [&](std::string_view tag) {
    const u32 count = U16(data, font_start + 4u);
    for (u32 i = 0u; i < count; ++i) {
      const size_t entry = font_start + 12u + 16u * static_cast<size_t>(i);
      if (std::memcmp(data + entry, tag.data(), tag.size()) == 0)
        return Table{U32(data, entry + 8u), U32(data, entry + 12u)};
    }
    return Table{};
  };
  for (const char *tag :
       {"cmap", "loca", "head", "glyf", "hhea", "hmtx", "kern", "GPOS", "CFF ", "maxp"}) {
    const Table table = find(tag);
    if (table.offset > font.size() || table.length > font.size() - table.offset)
      return BadFont("a table that does not fit in the file");
  }

  const Table cmap = find("cmap");
  for (u32 i = 0u; cmap.offset != 0u && i < U16(data, cmap.offset + 2u); ++i) {
    const size_t record = cmap.offset + 4u + 8u * static_cast<size_t>(i);
    if (record + 8u > font.size())
      return BadFont("a character map that does not fit in the file");
    const size_t map = cmap.offset + U32(data, record + 4u);
    if (map >= font.size())
      return BadFont("a character map that does not fit in the file");
    const u32 format = U16(data, map);
    if ((format == 12u || format == 13u) &&
        16u + 12u * static_cast<u64>(U32(data, map + 12u)) > font.size() - map)
      return BadFont("a character map that does not fit in the file");
  }
  if (const Table hhea = find("hhea");
      hhea.offset != 0u && static_cast<i16>(U16(data, hhea.offset + 4u)) <=
                               static_cast<i16>(U16(data, hhea.offset + 6u)))
    return BadFont("no line height");
  if (const Table gpos = find("GPOS"); gpos.offset != 0u && !CheckKerning(font, gpos.offset))
    return BadFont("kerning data that does not fit in the file");
  if (const Table cff = find("CFF ");
      find("glyf").offset == 0u && !CheckCff(font.subspan(cff.offset, cff.length)))
    return BadFont("damaged CFF outlines");
  return {};
}

/* Opens a font that sits at the start of `storage`, followed by kPaddingBytes zeros. */
[[nodiscard]] inline VoidResult InitFont(stbtt_fontinfo &info, std::span<u8> storage) {
  const std::span<const u8> font = storage.first(storage.size() - kPaddingBytes);
  const int start = stbtt_GetFontOffsetForIndex(storage.data(), 0);
  if (start < 0)
    return BadFont("no TrueType or OpenType header");
  MOSAIC_TRY(CheckFont(font, static_cast<size_t>(start)));
  if (stbtt_InitFont(&info, storage.data(), start) == 0)
    return BadFont("no usable outlines or character map");
  if (info.cff.size != 0) {
    /* From here on the library checks these against their size, once that is the real one. */
    const size_t offset = static_cast<size_t>(info.cff.data - storage.data());
    const int size = static_cast<int>(font.size() - offset);
    if (info.fdselect.size != 0)
      info.fdselect.size = size - static_cast<int>(info.fdselect.data - info.cff.data);
    info.cff.size = size;
  }
  return {};
}

/* Glyph 0, the missing-glyph box, for a character the font does not map to one of its glyphs. */
[[nodiscard]] inline int FindGlyph(const stbtt_fontinfo &info, u32 codepoint) {
  if (codepoint > 0x10FFFFu)
    return 0;
  const int glyph = stbtt_FindGlyphIndex(&info, static_cast<int>(codepoint));
  return glyph >= 0 && glyph < info.numGlyphs ? glyph : 0;
}

/* Runs a CFF outline without drawing it, because nested subroutines multiply. Each early success
   is a point where the library stops as well. */
[[nodiscard]] inline bool CheckCharstring(const stbtt_fontinfo &info, int glyph, u32 &cost) {
  stbtt__buf code = stbtt__cff_index_get(info.charstrings, glyph);
  stbtt__buf subroutines = info.subrs;
  if (info.fdselect.size != 0)
    subroutines = stbtt__cid_get_glyph_subrs(&info, glyph);
  stbtt__buf callers[10];
  int depth = 0, count = 0, mask_bits = 0;
  bool in_header = true, moved = false;
  f32 stack[48];
  while (code.cursor < code.size) {
    if (++cost > kMaxGlyphCost)
      return false;
    const u8 op = stbtt__buf_get8(&code);
    if (op == 255u || op == 28u || op >= 32u) {
      if (count == 48)
        return true;
      if (op == 255u) {
        stack[count++] = static_cast<f32>(static_cast<i32>(stbtt__buf_get32(&code))) / 65536.0f;
      } else {
        stbtt__buf_skip(&code, -1);
        stack[count++] = static_cast<f32>(static_cast<i16>(stbtt__cff_int(&code)));
      }
      continue;
    }
    if (op == 0x0Au || op == 0x1Du) { /* callsubr, callgsubr */
      if (count == 0 || depth == 10)
        return true;
      callers[depth++] = code;
      code = stbtt__get_subr(op == 0x0Au ? subroutines : info.gsubrs,
                             static_cast<int>(stack[--count]));
      if (code.size == 0)
        return true;
      code.cursor = 0;
      continue;
    }
    if (op == 0x0Bu) { /* return */
      if (depth == 0)
        return true;
      code = callers[--depth];
      continue;
    }
    if (op == 0x0Eu) /* endchar */
      return true;
    if (op == 0x01u || op == 0x03u || op == 0x12u || op == 0x17u) { /* stem hints */
      mask_bits += count / 2;
    } else if (op == 0x13u || op == 0x14u) { /* hintmask, cntrmask */
      if (in_header)
        mask_bits += count / 2;
      in_header = false;
      stbtt__buf_skip(&code, (mask_bits + 7) / 8);
    } else if (op == 0x15u || op == 0x04u || op == 0x16u) { /* the moves */
      in_header = false;
      moved = true;
    } else if (!moved) { /* a line or a curve, which needs a point to start from */
      return false;
    } else if (op == 0x0Cu) {
      (void)stbtt__buf_get8(&code);
    }
    count = 0;
  }
  return true;
}

/* Whether a component that passed CheckOutline keeps to 16-bit coordinates once `matrix` has placed
   it. The library computes the same and converts the result without a check. */
[[nodiscard]] inline bool FitsPlaced(const stbtt_fontinfo &info, int glyph,
                                     const f32 (&matrix)[6]) {
  stbtt_vertex *vertices = nullptr;
  const int count = stbtt_GetGlyphShape(&info, glyph, &vertices);
  const f32 scale_x = std::sqrt(matrix[0] * matrix[0] + matrix[1] * matrix[1]);
  const f32 scale_y = std::sqrt(matrix[2] * matrix[2] + matrix[3] * matrix[3]);
  const auto fits = [&](f32 x, f32 y) {
    return std::abs(scale_x * (matrix[0] * x + matrix[2] * y + matrix[4])) <= 32767.0f &&
           std::abs(scale_y * (matrix[1] * x + matrix[3] * y + matrix[5])) <= 32767.0f;
  };
  bool all_fit = true;
  for (int i = 0; i < count && all_fit; ++i)
    all_fit = fits(vertices[i].x, vertices[i].y) && fits(vertices[i].cx, vertices[i].cy);
  stbtt_FreeShape(&info, vertices);
  return all_fit;
}

[[nodiscard]] inline bool CheckOutline(const stbtt_fontinfo &info, size_t font_size, int glyph,
                                       u32 depth, u32 &cost) {
  if (glyph >= info.numGlyphs || info.indexToLocFormat >= 2)
    return true; /* the library draws nothing */
  const u8 *data = info.data;
  const bool wide = info.indexToLocFormat == 1;
  const size_t entry =
      static_cast<size_t>(info.loca) + static_cast<size_t>(glyph) * (wide ? 4u : 2u);
  const u64 begin = wide ? U32(data, entry) : U16(data, entry) * 2u;
  const u64 end = wide ? U32(data, entry + 4u) : U16(data, entry + 2u) * 2u;
  if (begin == end)
    return true;
  const size_t outline = static_cast<size_t>(info.glyf) + begin;
  if (outline >= font_size)
    return false;

  const i32 contours = static_cast<i16>(U16(data, outline));
  if (contours >= 0) {
    if (contours == 0)
      return true;
    const size_t ends = outline + 10u;
    const size_t contour_count = static_cast<size_t>(contours);
    const u32 points = U16(data, ends + 2u * contour_count - 2u) + 1u;
    cost += points + static_cast<u32>(contours);
    if (cost > kMaxGlyphCost)
      return false;
    /* A contour that starts off its curve needs a second point; the library reads one past the last
       point otherwise. */
    bool starts_at_last = points == 1u;
    for (size_t i = 0u; i + 1u < contour_count; ++i)
      starts_at_last |= U16(data, ends + 2u * i) + 2u == points;
    if (!starts_at_last)
      return true;
    size_t at = ends + 2u * contour_count;
    at += 2u + U16(data, at);
    u8 flags = 0u;
    for (u32 done = 0u; done < points;) {
      flags = data[at++];
      done += 1u + ((flags & 8u) != 0u ? data[at++] : 0u);
    }
    return (flags & 1u) != 0u;
  }

  if (depth == kMaxComponentDepth)
    return false;
  u32 flags = 0u;
  size_t at = outline + 10u;
  do {
    if (++cost > kMaxGlyphCost)
      return false;
    flags = U16(data, at);
    const int component = static_cast<int>(U16(data, at + 2u));
    if (!CheckOutline(info, font_size, component, depth + 1u, cost))
      return false;
    at += 4u;
    f32 matrix[6] = {1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f};
    const auto next_word = [&] {
      at += 2u;
      return static_cast<f32>(static_cast<i16>(U16(data, at - 2u)));
    };
    if ((flags & 2u) != 0u) { /* offsets, as words or bytes */
      for (f32 *offset : {&matrix[4], &matrix[5]})
        *offset = (flags & 1u) != 0u ? next_word() : static_cast<f32>(static_cast<i8>(data[at++]));
    }
    if ((flags & 8u) != 0u) { /* one scale, two scales or a matrix */
      matrix[0] = matrix[3] = next_word() / 16384.0f;
    } else if ((flags & 64u) != 0u) {
      matrix[0] = next_word() / 16384.0f;
      matrix[3] = next_word() / 16384.0f;
    } else if ((flags & 128u) != 0u) {
      for (size_t i = 0u; i < 4u; ++i)
        matrix[i] = next_word() / 16384.0f;
    }
    if (!FitsPlaced(info, component, matrix))
      return false;
  } while ((flags & 32u) != 0u);
  return true;
}

/* The size of a glyph's bitmap, or 0 by 0 for a glyph without one. */
struct GlyphExtent {
  i64 width = 0;
  i64 height = 0;
  u32 cost = 0u; /* points or operators of the outline */
};

/* The bitmap size of `glyph`, or an error when its outline is not safe to draw. */
[[nodiscard]] inline Result<GlyphExtent> CheckGlyph(const stbtt_fontinfo &info, size_t font_size,
                                                    int glyph, f32 scale) {
  GlyphExtent extent{};
  if (info.cff.size != 0 ? !CheckCharstring(info, glyph, extent.cost)
                         : !CheckOutline(info, font_size, glyph, 0u, extent.cost))
    return BadFont("a damaged outline");
  int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
  if (stbtt_GetGlyphBox(&info, glyph, &x0, &y0, &x1, &y1) == 0)
    return extent;
  /* Coordinates are 16-bit; a CFF outline can add up to more. */
  if (std::min({x0, y0, x1, y1}) < -32768 || std::max({x0, y0, x1, y1}) > 32767)
    return BadFont("an outline outside the coordinate range");
  stbtt_GetGlyphBitmapBox(&info, glyph, scale, scale, &x0, &y0, &x1, &y1);
  if (x1 > x0 && y1 > y0) {
    extent.width = static_cast<i64>(x1) - x0;
    extent.height = static_cast<i64>(y1) - y0;
  }
  return extent;
}

} /* namespace mosaic::gfx::truetype */
