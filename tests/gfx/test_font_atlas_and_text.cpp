#include <doctest.h>

#include <string>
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
  cfg.max_pages = 4u;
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

TEST_CASE("FontAtlasAndText HudRenderer flushes dirty FontAtlas before HudOverlay") {
  auto dev = rhi::RhiDevice::Create({});
  if (!dev) {
#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
    REQUIRE_MESSAGE(dev.has_value(), "Null RHI RhiDevice::Create failed: ", dev.error().message);
#else
    MESSAGE("Skipping: no RHI device: ", dev.error().message);
    return;
#endif
  }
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
