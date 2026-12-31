#include <doctest.h>

#include <algorithm>
#include <array>
#include <fstream>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <mosaic/gfx/font_atlas.hpp>
#include <mosaic/gfx/hud_renderer.hpp>
#include <mosaic/gfx/render_context.hpp>
#include <mosaic/gfx/staging_uploader.hpp>
#include <mosaic/gfx/text_layout.hpp>
#include <mosaic/rhi/rhi_device.hpp>

#include "test_stub_shaders.hpp"

using namespace mosaic;
using namespace mosaic::gfx;
using namespace mosaic::gfx::text;

TEST_CASE("FontAtlasAndText UTF-8 decoding and invalid fallback") {
  /* ASCII + 2-byte (U+00E9) + 3-byte (U+20AC) + 4-byte (U+1F600). */
  const std::string valid = "A\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80";
  const std::vector<u32> cps = DecodeUtf8(valid);
  REQUIRE(cps.size() == 4u);
  CHECK(cps[0] == static_cast<u32>('A'));
  CHECK(cps[1] == 0x00E9u);
  CHECK(cps[2] == 0x20ACu);
  CHECK(cps[3] == 0x1F600u);

  /* Overlong NUL (C0 80), UTF-16 surrogate (ED A0 80), and lone continuation byte (80). */
  const std::string invalid = "\xC0\x80\xED\xA0\x80\x80";
  const std::vector<u32> bad_cps = DecodeUtf8(invalid);
  REQUIRE_FALSE(bad_cps.empty());
  for (u32 cp : bad_cps) {
    CHECK(cp == 0xFFFDu);
  }
}

TEST_CASE("FontAtlasAndText HiDPI multi-scale caching and paging") {
  FontAtlasConfig cfg{};
  cfg.page_width = 64u;
  cfg.page_height = 64u;
  cfg.max_pages = 8u;
  cfg.glyph_padding = 2u;

  FontAtlas atlas = FontAtlas::CreateBuiltinFallback(cfg);
  const GlyphEntry *g1x = atlas.ResolveGlyph('A', 14.0f, 1.0f);
  const GlyphEntry *g2x = atlas.ResolveGlyph('A', 14.0f, 2.0f);
  REQUIRE(g1x != nullptr);
  REQUIRE(g2x != nullptr);
  CHECK(g1x->has_bitmap);
  CHECK(g2x->has_bitmap);
  CHECK(g2x->width > g1x->width);
  CHECK(atlas.CachedGlyphCount() == 2u);
  CHECK(atlas.HasDirtyRects());

  /* Force spillover onto page 2 by rasterizing many glyphs at larger size. */
  for (u32 cp = 'A'; cp <= 'Z'; ++cp) {
    const GlyphEntry *g = atlas.ResolveGlyph(cp, 28.0f, 1.0f);
    REQUIRE(g != nullptr);
  }
  CHECK(atlas.PageCount() >= 2u);
}

TEST_CASE("FontAtlasAndText SDF mode generates distance field glyphs") {
  FontAtlasConfig cfg{};
  cfg.page_width = 128u;
  cfg.page_height = 128u;
  cfg.mode = FontRenderMode::Sdf;
  cfg.sdf_padding = 4u;

  FontAtlas atlas = FontAtlas::CreateBuiltinFallback(cfg);
  CHECK(atlas.IsSdf());
  const GlyphEntry *g = atlas.ResolveGlyph('M', 14.0f, 1.0f);
  REQUIRE(g != nullptr);
  CHECK(g->is_sdf);
  CHECK(g->has_bitmap);
  CHECK(g->width > 8u);
  CHECK(g->height > 8u);
}

TEST_CASE("FontAtlasAndText layout wrapping, ellipsis, hit-testing, and caret") {
  FontAtlas atlas = FontAtlas::CreateBuiltinFallback();

  TextLayoutConfig wrap_cfg{};
  wrap_cfg.pixel_size = 14.0f;
  wrap_cfg.max_width = 80.0f;
  wrap_cfg.wrap = TextWrap::Word;
  const TextLayout wrapped = LayoutText(atlas, "Hello world from Mosaic", wrap_cfg);
  CHECK(wrapped.lines.size() >= 2u);
  CHECK(wrapped.height > wrapped.line_height);

  TextLayoutConfig ell_cfg{};
  ell_cfg.pixel_size = 14.0f;
  ell_cfg.max_width = 60.0f;
  ell_cfg.wrap = TextWrap::None;
  ell_cfg.ellipsis = true;
  const TextLayout truncated = LayoutText(atlas, "VeryLongSingleLineTitleText", ell_cfg);
  REQUIRE(truncated.lines.size() == 1u);
  REQUIRE(truncated.glyphs.size() >= 3u);
  CHECK(truncated.glyphs.back().codepoint == static_cast<u32>('.'));

  TextLayoutConfig single_cfg{};
  single_cfg.pixel_size = 14.0f;
  const TextLayout single = LayoutText(atlas, "ABCD", single_cfg);
  REQUIRE(single.lines.size() == 1u);
  REQUIRE(single.glyphs.size() == 4u);
  CHECK(HitTestByteOffset(single, 0.0f, 2.0f) == 0u);
  CHECK(HitTestByteOffset(single, 1000.0f, 2.0f) == 4u);
  const CaretVisual c0 = CaretForByteOffset(single, 0u);
  const CaretVisual c2 = CaretForByteOffset(single, 2u);
  CHECK(c0.x < c2.x);
  CHECK(c2.line_index == 0u);
}

#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
TEST_CASE("FontAtlasAndText HudRenderer flushes dirty FontAtlas before HudOverlay") {
  auto dev = rhi::RhiDevice::Create({});
  REQUIRE_MESSAGE(dev.has_value(), "Null RHI RhiDevice::Create failed: ", dev.error().message);
  test::StubShaders shaders;

  RenderContext ctx;
  REQUIRE(ctx.Initialize(**dev, {.width = 320u,
                                 .height = 240u,
                                 .enable_gpu_profiler = false,
                                 .create_swapchain = false})
              .has_value());

  auto uploader = StagingUploader::Create(**dev, 64u * 1024u);
  REQUIRE(uploader.has_value());

  auto hud = HudRenderer::Create(**dev, shaders.Get());
  REQUIRE(hud.has_value());

  FontAtlas atlas = FontAtlas::CreateBuiltinFallback();
  REQUIRE(atlas.BindDevice(**dev).has_value());

  TextLayoutConfig cfg{};
  cfg.pixel_size = 16.0f;
  hud->DrawUnicodeText(atlas, 10.0f, 12.0f, "Hello", glm::vec4{1.0f}, cfg);
  REQUIRE(hud->QuadCount() > 0u);
  REQUIRE_FALSE(hud->Batches().empty());
  CHECK(hud->Batches().front().mode == HudDrawMode::AlphaMaskR8);
  CHECK(atlas.HasDirtyRects());

  auto frame = ctx.BeginFrame(**dev);
  REQUIRE(frame.has_value());
  const GraphHandle color = frame->Target("Color", rhi::Format::B8G8R8A8_UNORM_SRGB, 320u, 240u);
  const HudInput input{
      .target = color,
      .pass_name = "HudOverlay",
      .font_atlas = &atlas,
      .font_uploader = &(*uploader),
  };
  const GraphHandle out = hud->AddToGraph(*frame, input);
  CHECK(out.IsValid());
  REQUIRE(ctx.EndFrame(**dev, *frame).has_value());
  CHECK_FALSE(atlas.HasDirtyRects());

  ctx.WaitIdle(**dev);
  atlas.Shutdown(**dev);
  hud->Destroy();
  ctx.Destroy(**dev);
}
#endif

namespace {

/* The font from the fuzz corpus: A, V, o, and odieresis built from components, with kerning. */
[[nodiscard]] std::vector<u8> ReadSeedFont(const char *name) {
  std::ifstream in(std::string(MOSAIC_TEST_SOURCE_ROOT "/tests/fuzz/corpus/font/") + name,
                   std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

/* The directory entry of `tag`: checksum at +4, offset at +8, length at +12. */
[[nodiscard]] size_t TableEntry(const std::vector<u8> &font, std::string_view tag) {
  for (size_t at = 12u; at + 16u <= font.size(); at += 16u) {
    if (std::equal(tag.begin(), tag.end(), font.begin() + static_cast<std::ptrdiff_t>(at)))
      return at;
  }
  return 0u;
}

[[nodiscard]] u32 ReadBe32(const std::vector<u8> &font, size_t at) {
  return (u32{font[at]} << 24u) | (u32{font[at + 1u]} << 16u) | (u32{font[at + 2u]} << 8u) |
         font[at + 3u];
}

void WriteBe32(std::vector<u8> &font, size_t at, u32 value) {
  for (u32 i = 0u; i < 4u; ++i)
    font[at + i] = static_cast<u8>(value >> (24u - 8u * i));
}

} /* namespace */

TEST_CASE("FontAtlas draws TrueType and CFF outlines") {
  for (const char *name : {"outlines.ttf", "outlines.otf"}) {
    CAPTURE(name);
    for (const FontRenderMode mode : {FontRenderMode::Bitmap, FontRenderMode::Sdf}) {
      FontAtlasConfig cfg{};
      cfg.mode = mode;
      auto atlas = FontAtlas::CreateFromTtfMemory(ReadSeedFont(name), cfg);
      REQUIRE(atlas.has_value());
      for (const u32 codepoint : {u32{'A'}, u32{'V'}, u32{'o'}, 0xF6u, 0x1F600u, 0x4E00u}) {
        CAPTURE(codepoint);
        const GlyphEntry *glyph = atlas->ResolveGlyph(codepoint, 32.0f);
        REQUIRE(glyph != nullptr);
        CHECK(glyph->has_bitmap);
      }
      CHECK(atlas->ResolveGlyph(0xF6u, 32.0f)->height > atlas->ResolveGlyph('o', 32.0f)->height);
      const GlyphEntry *space = atlas->ResolveGlyph(' ', 32.0f);
      REQUIRE(space != nullptr);
      CHECK_FALSE(space->has_bitmap);
      CHECK(space->advance > 0.0f);
      CHECK(atlas->Kerning('A', 'V', 32.0f) < 0.0f);
      CHECK(atlas->Kerning('V', 'V', 32.0f) == 0.0f);
      /* Larger than a page: refused, as before, but without a bitmap of that size. */
      CHECK(atlas->ResolveGlyph('A', 4000.0f) == nullptr);
    }
  }
}

TEST_CASE("FontAtlas rejects fonts that reach outside their file") {
  const std::vector<u8> font = ReadSeedFont("outlines.ttf");
  const std::vector<u8> cff = ReadSeedFont("outlines.otf");
  REQUIRE(font.size() > 12u);
  REQUIRE(cff.size() > 12u);
  const auto opens = [](const std::vector<u8> &bytes) {
    return FontAtlas::CreateFromTtfMemory(bytes).has_value();
  };
  CHECK(opens(font));
  CHECK(opens(cff));

  /* What is missing at the end reads as zeros, so a short cut can leave some glyphs. */
  for (const std::vector<u8> *whole : {&font, &cff}) {
    for (size_t size = 0u; size < whole->size(); size += 7u) {
      CAPTURE(size);
      auto cut = FontAtlas::CreateFromTtfMemory(std::span(*whole).first(size));
      if (size < whole->size() / 2u)
        CHECK_FALSE(cut.has_value());
      if (cut.has_value())
        (void)cut->ResolveGlyph(0xF6u, 32.0f);
    }
  }
  for (const std::string_view tag : {"cmap", "glyf", "loca", "head", "hhea", "hmtx", "GPOS"}) {
    CAPTURE(tag);
    std::vector<u8> moved = font;
    const size_t entry = TableEntry(moved, tag);
    REQUIRE(entry != 0u);
    WriteBe32(moved, entry + 8u, 0x7FFFFFF0u);
    CHECK_FALSE(opens(moved));
  }
  {
    std::vector<u8> flat = font;
    WriteBe32(flat, ReadBe32(flat, TableEntry(flat, "hhea") + 8u) + 4u, 0u);
    CHECK_FALSE(opens(flat));
  }
  {
    /* A glyph without a usable outline is refused on its own; the rest of the font still draws. */
    std::vector<u8> damaged = font;
    const size_t glyf = ReadBe32(damaged, TableEntry(damaged, "glyf") + 8u);
    const size_t loca = ReadBe32(damaged, TableEntry(damaged, "loca") + 8u);
    /* Glyph 6 is the composite: its first component becomes itself. */
    const size_t composite =
        glyf + 2u * ((size_t{damaged[loca + 12u]} << 8u) | damaged[loca + 13u]);
    REQUIRE(damaged[composite] == 0xFFu);
    damaged[composite + 12u] = 0u;
    damaged[composite + 13u] = 6u;
    auto atlas = FontAtlas::CreateFromTtfMemory(damaged);
    REQUIRE(atlas.has_value());
    CHECK(atlas->ResolveGlyph(0xF6u, 32.0f) == nullptr);
    CHECK(atlas->ResolveGlyph('A', 32.0f) != nullptr);
  }
  {
    /* A component that is placed outside the 16-bit coordinates. */
    auto atlas = FontAtlas::CreateFromTtfMemory(ReadSeedFont("component_range.ttf"));
    REQUIRE(atlas.has_value());
    CHECK(atlas->ResolveGlyph(0xF6u, 32.0f) == nullptr);
    CHECK(atlas->ResolveGlyph('A', 32.0f) != nullptr);
  }
  for (const FontRenderMode mode : {FontRenderMode::Bitmap, FontRenderMode::Sdf}) {
    /* A CFF outline has to move to its first point. */
    std::vector<u8> damaged = cff;
    const std::array<u8, 6> first_move{0xF8u, 0xECu, 0x9Fu, 0xF9u, 0x50u, 0x15u}; /* of V */
    const auto move = std::ranges::search(damaged, first_move);
    REQUIRE_FALSE(move.empty());
    move.back() = 0x05u; /* rlineto */
    FontAtlasConfig cfg{};
    cfg.mode = mode;
    auto atlas = FontAtlas::CreateFromTtfMemory(damaged, cfg);
    REQUIRE(atlas.has_value());
    CHECK(atlas->ResolveGlyph('V', 32.0f) == nullptr);
    CHECK(atlas->ResolveGlyph('A', 32.0f) != nullptr);
  }
}
