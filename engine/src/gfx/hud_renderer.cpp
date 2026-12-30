#include <mosaic/gfx/hud_renderer.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <utility>

#include <mosaic/assets/assets.hpp>
#include <mosaic/gfx/staging_uploader.hpp>
#include <mosaic/gfx/texture_utils.hpp>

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

#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include <imstb_truetype.h>

#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

namespace mosaic::gfx {

namespace {

constexpr u64 kInitialBufferBytes = u64{64} * u64{1024};
constexpr u32 kGlyphWidth = 5u;
constexpr u32 kGlyphHeight = 7u;
constexpr f32 kGlyphAdvanceX = 6.0f;
constexpr f32 kGlyphAdvanceY = 8.0f;
constexpr u8 kFirstChar = 32u;
constexpr u8 kLastChar = 126u;
constexpr size_t kGlyphCount = static_cast<size_t>(kLastChar - kFirstChar + 1u);
constexpr u32 kMaxAtlasDimension = 8192u;

/* Built-in 5x7 ASCII bitmap font covering ' ' (32) through '~' (126).
 * Each glyph stores 7 rows; bit 4 is the leftmost pixel and bit 0 is the
 * rightmost pixel. */
constexpr std::array<std::array<u8, kGlyphHeight>, kGlyphCount> kFont5x7 = {{
    /* 32 ' ' */ {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    /* 33 '!' */ {0x04, 0x04, 0x04, 0x04, 0x04, 0x00, 0x04},
    /* 34 '"' */ {0x0A, 0x0A, 0x0A, 0x00, 0x00, 0x00, 0x00},
    /* 35 '#' */ {0x0A, 0x1F, 0x0A, 0x0A, 0x1F, 0x0A, 0x00},
    /* 36 '$' */ {0x04, 0x0F, 0x14, 0x0E, 0x05, 0x1E, 0x04},
    /* 37 '%' */ {0x18, 0x19, 0x02, 0x04, 0x08, 0x13, 0x03},
    /* 38 '&' */ {0x0C, 0x12, 0x14, 0x08, 0x15, 0x12, 0x0D},
    /* 39 ''' */ {0x04, 0x04, 0x08, 0x00, 0x00, 0x00, 0x00},
    /* 40 '(' */ {0x02, 0x04, 0x08, 0x08, 0x08, 0x04, 0x02},
    /* 41 ')' */ {0x08, 0x04, 0x02, 0x02, 0x02, 0x04, 0x08},
    /* 42 '*' */ {0x00, 0x0A, 0x04, 0x1F, 0x04, 0x0A, 0x00},
    /* 43 '+' */ {0x00, 0x04, 0x04, 0x1F, 0x04, 0x04, 0x00},
    /* 44 ',' */ {0x00, 0x00, 0x00, 0x00, 0x04, 0x04, 0x08},
    /* 45 '-' */ {0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00},
    /* 46 '.' */ {0x00, 0x00, 0x00, 0x00, 0x00, 0x06, 0x06},
    /* 47 '/' */ {0x01, 0x01, 0x02, 0x04, 0x08, 0x10, 0x10},
    /* 48 '0' */ {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E},
    /* 49 '1' */ {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E},
    /* 50 '2' */ {0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F},
    /* 51 '3' */ {0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E},
    /* 52 '4' */ {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02},
    /* 53 '5' */ {0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E},
    /* 54 '6' */ {0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E},
    /* 55 '7' */ {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08},
    /* 56 '8' */ {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E},
    /* 57 '9' */ {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C},
    /* 58 ':' */ {0x00, 0x06, 0x06, 0x00, 0x06, 0x06, 0x00},
    /* 59 ';' */ {0x00, 0x06, 0x06, 0x00, 0x06, 0x04, 0x08},
    /* 60 '<' */ {0x02, 0x04, 0x08, 0x10, 0x08, 0x04, 0x02},
    /* 61 '=' */ {0x00, 0x00, 0x1F, 0x00, 0x1F, 0x00, 0x00},
    /* 62 '>' */ {0x08, 0x04, 0x02, 0x01, 0x02, 0x04, 0x08},
    /* 63 '?' */ {0x0E, 0x11, 0x01, 0x02, 0x04, 0x00, 0x04},
    /* 64 '@' */ {0x0E, 0x11, 0x17, 0x15, 0x17, 0x10, 0x0E},
    /* 65 'A' */ {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11},
    /* 66 'B' */ {0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E},
    /* 67 'C' */ {0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E},
    /* 68 'D' */ {0x1C, 0x12, 0x11, 0x11, 0x11, 0x12, 0x1C},
    /* 69 'E' */ {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F},
    /* 70 'F' */ {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10},
    /* 71 'G' */ {0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F},
    /* 72 'H' */ {0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11},
    /* 73 'I' */ {0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E},
    /* 74 'J' */ {0x07, 0x02, 0x02, 0x02, 0x02, 0x12, 0x0C},
    /* 75 'K' */ {0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11},
    /* 76 'L' */ {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F},
    /* 77 'M' */ {0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11},
    /* 78 'N' */ {0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11},
    /* 79 'O' */ {0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E},
    /* 80 'P' */ {0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10},
    /* 81 'Q' */ {0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D},
    /* 82 'R' */ {0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11},
    /* 83 'S' */ {0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E},
    /* 84 'T' */ {0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04},
    /* 85 'U' */ {0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E},
    /* 86 'V' */ {0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04},
    /* 87 'W' */ {0x11, 0x11, 0x11, 0x15, 0x15, 0x1B, 0x11},
    /* 88 'X' */ {0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11},
    /* 89 'Y' */ {0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04},
    /* 90 'Z' */ {0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F},
    /* 91 '[' */ {0x0E, 0x08, 0x08, 0x08, 0x08, 0x08, 0x0E},
    /* 92 '\' */ {0x10, 0x10, 0x08, 0x04, 0x02, 0x01, 0x01},
    /* 93 ']' */ {0x0E, 0x02, 0x02, 0x02, 0x02, 0x02, 0x0E},
    /* 94 '^' */ {0x04, 0x0A, 0x11, 0x00, 0x00, 0x00, 0x00},
    /* 95 '_' */ {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F},
    /* 96 '`' */ {0x08, 0x04, 0x02, 0x00, 0x00, 0x00, 0x00},
    /* 97 'a' */ {0x00, 0x00, 0x0E, 0x01, 0x0F, 0x11, 0x0F},
    /* 98 'b' */ {0x10, 0x10, 0x16, 0x19, 0x11, 0x11, 0x1E},
    /* 99 'c' */ {0x00, 0x00, 0x0E, 0x10, 0x10, 0x11, 0x0E},
    /* 100 'd' */ {0x01, 0x01, 0x0D, 0x13, 0x11, 0x11, 0x0F},
    /* 101 'e' */ {0x00, 0x00, 0x0E, 0x11, 0x1F, 0x10, 0x0E},
    /* 102 'f' */ {0x06, 0x09, 0x08, 0x1C, 0x08, 0x08, 0x08},
    /* 103 'g' */ {0x00, 0x0F, 0x11, 0x11, 0x0F, 0x01, 0x0E},
    /* 104 'h' */ {0x10, 0x10, 0x16, 0x19, 0x11, 0x11, 0x11},
    /* 105 'i' */ {0x04, 0x00, 0x0C, 0x04, 0x04, 0x04, 0x0E},
    /* 106 'j' */ {0x02, 0x00, 0x06, 0x02, 0x02, 0x12, 0x0C},
    /* 107 'k' */ {0x10, 0x10, 0x12, 0x14, 0x18, 0x14, 0x12},
    /* 108 'l' */ {0x0C, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E},
    /* 109 'm' */ {0x00, 0x00, 0x1A, 0x15, 0x15, 0x11, 0x11},
    /* 110 'n' */ {0x00, 0x00, 0x16, 0x19, 0x11, 0x11, 0x11},
    /* 111 'o' */ {0x00, 0x00, 0x0E, 0x11, 0x11, 0x11, 0x0E},
    /* 112 'p' */ {0x00, 0x00, 0x1E, 0x11, 0x1E, 0x10, 0x10},
    /* 113 'q' */ {0x00, 0x00, 0x0D, 0x13, 0x0F, 0x01, 0x01},
    /* 114 'r' */ {0x00, 0x00, 0x16, 0x19, 0x10, 0x10, 0x10},
    /* 115 's' */ {0x00, 0x00, 0x0F, 0x10, 0x0E, 0x01, 0x1E},
    /* 116 't' */ {0x08, 0x08, 0x1C, 0x08, 0x08, 0x09, 0x06},
    /* 117 'u' */ {0x00, 0x00, 0x11, 0x11, 0x11, 0x13, 0x0D},
    /* 118 'v' */ {0x00, 0x00, 0x11, 0x11, 0x11, 0x0A, 0x04},
    /* 119 'w' */ {0x00, 0x00, 0x11, 0x11, 0x15, 0x15, 0x0A},
    /* 120 'x' */ {0x00, 0x00, 0x11, 0x0A, 0x04, 0x0A, 0x11},
    /* 121 'y' */ {0x00, 0x00, 0x11, 0x11, 0x0F, 0x01, 0x0E},
    /* 122 'z' */ {0x00, 0x00, 0x1F, 0x02, 0x04, 0x08, 0x1F},
    /* 123 '{' */ {0x02, 0x04, 0x04, 0x08, 0x04, 0x04, 0x02},
    /* 124 '|' */ {0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04},
    /* 125 '}' */ {0x08, 0x04, 0x04, 0x02, 0x04, 0x04, 0x08},
    /* 126 '~' */ {0x00, 0x00, 0x08, 0x15, 0x02, 0x00, 0x00},
}};
static_assert(kFont5x7.size() == 95u);

} /* namespace */

Result<HudFontAtlas> HudFontAtlas::BakeFromTtfMemory(std::span<const u8> ttf_bytes,
                                                     f32 pixel_height, u32 atlas_w, u32 atlas_h) {
  if (ttf_bytes.size() < 12u || !std::isfinite(pixel_height) || pixel_height <= 0.0f ||
      atlas_w == 0u || atlas_h == 0u || atlas_w > kMaxAtlasDimension ||
      atlas_h > kMaxAtlasDimension) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "HudFontAtlas::BakeFromTtfMemory: invalid inputs"});
  }

  const int font_offset = stbtt_GetFontOffsetForIndex(ttf_bytes.data(), 0);
  if (font_offset < 0 || static_cast<size_t>(font_offset) >= ttf_bytes.size()) {
    return std::unexpected(
        Error{ErrorCategory::ParseFailure, "HudFontAtlas::BakeFromTtfMemory: invalid TTF header"});
  }

  stbtt_fontinfo font_info{};
  if (stbtt_InitFont(&font_info, ttf_bytes.data(), font_offset) == 0) {
    return std::unexpected(Error{ErrorCategory::ParseFailure,
                                 "HudFontAtlas::BakeFromTtfMemory: failed to initialize TTF font"});
  }

  const size_t texel_count = static_cast<size_t>(atlas_w) * static_cast<size_t>(atlas_h);
  std::vector<u8> alpha_bitmap(texel_count, 0u);
  std::array<stbtt_bakedchar, kGlyphCount> baked{};

  const int bake_res = stbtt_BakeFontBitmap(ttf_bytes.data(), font_offset, pixel_height,
                                            alpha_bitmap.data(), static_cast<int>(atlas_w),
                                            static_cast<int>(atlas_h), static_cast<int>(kFirstChar),
                                            static_cast<int>(kGlyphCount), baked.data());
  if (bake_res <= 0) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument,
              "HudFontAtlas::BakeFromTtfMemory: font glyphs did not fit in atlas"});
  }

  int raw_ascent = 0;
  int raw_descent = 0;
  int raw_line_gap = 0;
  stbtt_GetFontVMetrics(&font_info, &raw_ascent, &raw_descent, &raw_line_gap);
  const f32 scale = stbtt_ScaleForPixelHeight(&font_info, pixel_height);

  HudFontAtlas atlas{};
  atlas.atlas_w = atlas_w;
  atlas.atlas_h = atlas_h;
  atlas.pixel_height = pixel_height;
  atlas.ascent = static_cast<f32>(raw_ascent) * scale;
  const f32 computed_line_h = static_cast<f32>(raw_ascent - raw_descent + raw_line_gap) * scale;
  atlas.line_height = (computed_line_h > 0.0f) ? computed_line_h : pixel_height;

  atlas.pixels_rgba8.resize(texel_count * 4u);
  for (size_t i = 0u; i < texel_count; ++i) {
    const size_t dst = i * 4u;
    atlas.pixels_rgba8[dst + 0u] = 255u;
    atlas.pixels_rgba8[dst + 1u] = 255u;
    atlas.pixels_rgba8[dst + 2u] = 255u;
    atlas.pixels_rgba8[dst + 3u] = alpha_bitmap[i];
  }

  const f32 inv_w = 1.0f / static_cast<f32>(atlas_w);
  const f32 inv_h = 1.0f / static_cast<f32>(atlas_h);
  for (size_t i = 0u; i < kGlyphCount; ++i) {
    const stbtt_bakedchar &b = baked[i];
    HudGlyphMetrics &g = atlas.glyphs[i];
    g.x0 = static_cast<f32>(b.x0);
    g.y0 = static_cast<f32>(b.y0);
    g.x1 = static_cast<f32>(b.x1);
    g.y1 = static_cast<f32>(b.y1);
    g.u0 = g.x0 * inv_w;
    g.v0 = g.y0 * inv_h;
    g.u1 = g.x1 * inv_w;
    g.v1 = g.y1 * inv_h;
    g.xoff = b.xoff;
    g.yoff = b.yoff;
    g.xadvance = b.xadvance;
  }

  return atlas;
}

VoidResult HudFontAtlas::Upload(rhi::RhiDevice &rhi_device, StagingUploader &uploader,
                                rhi::CommandEncoder &encoder, rhi::SamplerHandle sampler) {
  const size_t expected_bytes = static_cast<size_t>(atlas_w) * static_cast<size_t>(atlas_h) * 4u;
  if (atlas_w == 0u || atlas_h == 0u || pixels_rgba8.size() != expected_bytes || !sampler) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "HudFontAtlas::Upload: invalid atlas or sampler"});
  }

  auto samp_slot = rhi_device.GetBindlessIndex(sampler, rhi::DescriptorTable::Sampler);
  if (!samp_slot) {
    return std::unexpected(samp_slot.error());
  }

  auto gpu_tex = UploadTexture2D(rhi_device, uploader, encoder, atlas_w, atlas_h, pixels_rgba8,
                                 rhi::Format::R8G8B8A8_UNORM, false);
  if (!gpu_tex) {
    return std::unexpected(gpu_tex.error());
  }

  Shutdown(rhi_device);
  texture = gpu_tex->texture;
  texture_slot = gpu_tex->bindless_slot;
  sampler_slot = *samp_slot;
  this->device = &rhi_device;
  return {};
}

HudFontAtlas::HudFontAtlas(HudFontAtlas &&other) noexcept
    : glyphs(other.glyphs), pixels_rgba8(std::move(other.pixels_rgba8)),
      atlas_w(std::exchange(other.atlas_w, 0u)), atlas_h(std::exchange(other.atlas_h, 0u)),
      pixel_height(std::exchange(other.pixel_height, 0.0f)),
      ascent(std::exchange(other.ascent, 0.0f)),
      line_height(std::exchange(other.line_height, 0.0f)),
      texture(std::exchange(other.texture, rhi::TextureHandle{})),
      texture_slot(std::exchange(other.texture_slot, 0u)),
      sampler_slot(std::exchange(other.sampler_slot, 0u)),
      device(std::exchange(other.device, nullptr)) {}

HudFontAtlas &HudFontAtlas::operator=(HudFontAtlas &&other) noexcept {
  if (this != &other) {
    Shutdown();
    glyphs = other.glyphs;
    pixels_rgba8 = std::move(other.pixels_rgba8);
    atlas_w = std::exchange(other.atlas_w, 0u);
    atlas_h = std::exchange(other.atlas_h, 0u);
    pixel_height = std::exchange(other.pixel_height, 0.0f);
    ascent = std::exchange(other.ascent, 0.0f);
    line_height = std::exchange(other.line_height, 0.0f);
    texture = std::exchange(other.texture, rhi::TextureHandle{});
    texture_slot = std::exchange(other.texture_slot, 0u);
    sampler_slot = std::exchange(other.sampler_slot, 0u);
    device = std::exchange(other.device, nullptr);
  }
  return *this;
}

HudFontAtlas::~HudFontAtlas() noexcept { Shutdown(); }

void HudFontAtlas::Shutdown(rhi::RhiDevice &dev) noexcept {
  if (texture) {
    (void)dev.Destroy(texture);
    texture = {};
  }
  texture_slot = 0u;
  sampler_slot = 0u;
  device = nullptr;
}

void HudFontAtlas::Shutdown() noexcept {
  if (device != nullptr) {
    Shutdown(*device);
  }
}

namespace {

[[nodiscard]] const HudGlyphMetrics &TtfGlyph(const HudFontAtlas &font, char ch) noexcept {
  const u8 code = static_cast<u8>(ch);
  const u8 shown = (code >= HudFontAtlas::kFirstChar && code <= HudFontAtlas::kLastChar)
                       ? code
                       : static_cast<u8>('?');
  return font.glyphs[static_cast<size_t>(shown - HudFontAtlas::kFirstChar)];
}

[[nodiscard]] f32 TtfSpaceAdvance(const HudFontAtlas &font) noexcept {
  return (font.glyphs[0].xadvance > 0.0f) ? font.glyphs[0].xadvance : font.pixel_height * 0.5f;
}

} /* namespace */

constexpr u32 kUiFlagEncodeSrgb = 1u << 2u; /* see UiPush::flags in ui_quad.slang */

struct UiPushConstants {
  f32 inv_viewport_x = 0.0f;
  f32 inv_viewport_y = 0.0f;
  u32 texture_slot = 0u;
  u32 sampler_slot = 0u;
  u32 flags = 0u;
  f32 sdf_px_range = 0.0f;
  f32 sdf_edge = 0.5f;
  u32 reserved = 0u;
};
static_assert(sizeof(UiPushConstants) == 32u, "UiPushConstants must match 32-byte UiPush layout.");

HudRenderer::HudRenderer(HudRenderer &&other) noexcept
    : device_(std::exchange(other.device_, nullptr)), vertices_(std::move(other.vertices_)),
      batches_(std::move(other.batches_)), scissor_stack_(std::move(other.scissor_stack_)),
      vertex_ring_(std::move(other.vertex_ring_)),
      ui_vs_(std::exchange(other.ui_vs_, rhi::ShaderHandle{})),
      ui_fs_(std::exchange(other.ui_fs_, rhi::ShaderHandle{})),
      ui_pipeline_(std::exchange(other.ui_pipeline_, rhi::PipelineHandle{})),
      additive_pipeline_(std::exchange(other.additive_pipeline_, rhi::PipelineHandle{})),
      blend_(std::exchange(other.blend_, HudBlend::Alpha)),
      output_format_(std::exchange(other.output_format_, rhi::Format::UNKNOWN)),
      encode_srgb_(std::exchange(other.encode_srgb_, false)) {}

HudRenderer &HudRenderer::operator=(HudRenderer &&other) noexcept {
  if (this != &other) {
    Destroy();
    device_ = std::exchange(other.device_, nullptr);
    vertices_ = std::move(other.vertices_);
    batches_ = std::move(other.batches_);
    scissor_stack_ = std::move(other.scissor_stack_);
    vertex_ring_ = std::move(other.vertex_ring_);
    ui_vs_ = std::exchange(other.ui_vs_, rhi::ShaderHandle{});
    ui_fs_ = std::exchange(other.ui_fs_, rhi::ShaderHandle{});
    ui_pipeline_ = std::exchange(other.ui_pipeline_, rhi::PipelineHandle{});
    additive_pipeline_ = std::exchange(other.additive_pipeline_, rhi::PipelineHandle{});
    blend_ = std::exchange(other.blend_, HudBlend::Alpha);
    output_format_ = std::exchange(other.output_format_, rhi::Format::UNKNOWN);
    encode_srgb_ = std::exchange(other.encode_srgb_, false);
  }
  return *this;
}

HudRenderer::~HudRenderer() noexcept { Destroy(); }

void HudRenderer::Clear() {
  vertices_.clear();
  batches_.clear();
  scissor_stack_.clear();
  blend_ = HudBlend::Alpha;
}

HudScissorRect HudRenderer::CurrentScissor() const noexcept {
  if (scissor_stack_.empty()) {
    return HudScissorRect{};
  }
  return scissor_stack_.back();
}

void HudRenderer::EmitQuad(f32 x, f32 y, f32 w, f32 h, const glm::vec2 &uv_min,
                           const glm::vec2 &uv_max, const glm::vec4 &color, u32 texture_slot,
                           u32 sampler_slot, HudDrawMode mode, f32 sdf_px_range, f32 sdf_edge) {
  if (w <= 0.0f || h <= 0.0f) {
    return;
  }
  DrawQuadWithMode(
      {glm::vec2{x, y}, glm::vec2{x + w, y}, glm::vec2{x + w, y + h}, glm::vec2{x, y + h}}, color,
      texture_slot, sampler_slot, uv_min, uv_max, mode, sdf_px_range, sdf_edge);
}

void HudRenderer::DrawQuad(const std::array<glm::vec2, 4> &corners, const glm::vec4 &color,
                           u32 texture_slot, u32 sampler_slot, const glm::vec2 &uv_min,
                           const glm::vec2 &uv_max) {
  DrawQuadWithMode(corners, color, texture_slot, sampler_slot, uv_min, uv_max, HudDrawMode::Rgba,
                   0.0f, 0.5f);
}

void HudRenderer::DrawQuadWithMode(const std::array<glm::vec2, 4> &corners, const glm::vec4 &color,
                                   u32 texture_slot, u32 sampler_slot, const glm::vec2 &uv_min,
                                   const glm::vec2 &uv_max, HudDrawMode mode, f32 sdf_px_range,
                                   f32 sdf_edge) {
  const u32 packed_rgba = PackRGBA8(color);

  const HudVertex tl{corners[0].x, corners[0].y, uv_min.x, uv_min.y, packed_rgba};
  const HudVertex tr{corners[1].x, corners[1].y, uv_max.x, uv_min.y, packed_rgba};
  const HudVertex br{corners[2].x, corners[2].y, uv_max.x, uv_max.y, packed_rgba};
  const HudVertex bl{corners[3].x, corners[3].y, uv_min.x, uv_max.y, packed_rgba};

  const u32 first_vertex = static_cast<u32>(vertices_.size());
  const HudScissorRect scissor = CurrentScissor();
  const u32 eff_sampler = (texture_slot != 0u) ? sampler_slot : 0u;
  const HudDrawMode eff_mode = (texture_slot != 0u) ? mode : HudDrawMode::Rgba;
  const f32 eff_px_range = (eff_mode == HudDrawMode::SdfR8) ? sdf_px_range : 0.0f;
  const f32 eff_edge = (eff_mode == HudDrawMode::SdfR8) ? sdf_edge : 0.5f;

  /* Two triangles covering the screen-space quad. */
  vertices_.push_back(tl);
  vertices_.push_back(bl);
  vertices_.push_back(br);

  vertices_.push_back(tl);
  vertices_.push_back(br);
  vertices_.push_back(tr);

  if (!batches_.empty()) {
    HudDrawBatch &last = batches_.back();
    if (last.texture_slot == texture_slot && last.sampler_slot == eff_sampler &&
        last.scissor == scissor && last.blend == blend_ && last.mode == eff_mode &&
        last.sdf_px_range == eff_px_range && last.sdf_edge == eff_edge &&
        (last.first_vertex + last.vertex_count) == first_vertex) {
      last.vertex_count += 6u;
      return;
    }
  }

  batches_.push_back(HudDrawBatch{
      .first_vertex = first_vertex,
      .vertex_count = 6u,
      .texture_slot = texture_slot,
      .sampler_slot = eff_sampler,
      .scissor = scissor,
      .blend = blend_,
      .mode = eff_mode,
      .sdf_px_range = eff_px_range,
      .sdf_edge = eff_edge,
  });
}

void HudRenderer::DrawRect(f32 x, f32 y, f32 w, f32 h, const glm::vec4 &color) {
  EmitQuad(x, y, w, h, glm::vec2{0.0f, 0.0f}, glm::vec2{1.0f, 1.0f}, color, 0u, 0u);
}

void HudRenderer::DrawTexturedRect(f32 x, f32 y, f32 w, f32 h, u32 texture_bindless,
                                   u32 sampler_bindless, const glm::vec4 &tint,
                                   const glm::vec2 &uv_min, const glm::vec2 &uv_max) {
  EmitQuad(x, y, w, h, uv_min, uv_max, tint, texture_bindless, sampler_bindless);
}

void HudRenderer::DrawNineSlice(f32 x, f32 y, f32 w, f32 h, f32 border_left, f32 border_top,
                                f32 border_right, f32 border_bottom, u32 texture_bindless,
                                u32 sampler_bindless, f32 tex_w, f32 tex_h, const glm::vec4 &tint) {
  if (w <= 0.0f || h <= 0.0f || tex_w <= 0.0f || tex_h <= 0.0f) {
    return;
  }

  f32 bl = std::max(border_left, 0.0f);
  f32 br = std::max(border_right, 0.0f);
  f32 bt = std::max(border_top, 0.0f);
  f32 bb = std::max(border_bottom, 0.0f);

  /* Proportionally shrink borders if the destination rect is smaller than their
   * sum so corners never invert or overlap. */
  if (bl + br > w && (bl + br) > 0.0f) {
    const f32 scale = w / (bl + br);
    bl *= scale;
    br *= scale;
  }
  if (bt + bb > h && (bt + bb) > 0.0f) {
    const f32 scale = h / (bt + bb);
    bt *= scale;
    bb *= scale;
  }

  const f32 xs[4] = {x, x + bl, x + w - br, x + w};
  const f32 ys[4] = {y, y + bt, y + h - bb, y + h};

  const f32 u_left = std::clamp(border_left / tex_w, 0.0f, 1.0f);
  const f32 u_right = std::clamp(1.0f - border_right / tex_w, u_left, 1.0f);
  const f32 v_top = std::clamp(border_top / tex_h, 0.0f, 1.0f);
  const f32 v_bottom = std::clamp(1.0f - border_bottom / tex_h, v_top, 1.0f);

  const f32 us[4] = {0.0f, u_left, u_right, 1.0f};
  const f32 vs[4] = {0.0f, v_top, v_bottom, 1.0f};

  for (u32 row = 0u; row < 3u; ++row) {
    const f32 rh = ys[row + 1u] - ys[row];
    if (rh <= 0.0f) {
      continue;
    }
    for (u32 col = 0u; col < 3u; ++col) {
      const f32 cw = xs[col + 1u] - xs[col];
      if (cw <= 0.0f) {
        continue;
      }
      EmitQuad(xs[col], ys[row], cw, rh, glm::vec2{us[col], vs[row]},
               glm::vec2{us[col + 1u], vs[row + 1u]}, tint, texture_bindless, sampler_bindless);
    }
  }
}

void HudRenderer::PushScissor(i32 x, i32 y, u32 w, u32 h) {
  HudScissorRect next{x, y, w, h, true};
  if (!scissor_stack_.empty()) {
    const HudScissorRect &parent = scissor_stack_.back();
    const i64 x0 = std::max<i64>(parent.x, next.x);
    const i64 y0 = std::max<i64>(parent.y, next.y);
    const i64 x1 = std::min<i64>(static_cast<i64>(parent.x) + static_cast<i64>(parent.width),
                                 static_cast<i64>(next.x) + static_cast<i64>(next.width));
    const i64 y1 = std::min<i64>(static_cast<i64>(parent.y) + static_cast<i64>(parent.height),
                                 static_cast<i64>(next.y) + static_cast<i64>(next.height));
    next.x = static_cast<i32>(x0);
    next.y = static_cast<i32>(y0);
    next.width = (x1 > x0) ? static_cast<u32>(x1 - x0) : 0u;
    next.height = (y1 > y0) ? static_cast<u32>(y1 - y0) : 0u;
  }
  scissor_stack_.push_back(next);
}

void HudRenderer::PopScissor() {
  if (!scissor_stack_.empty()) {
    scissor_stack_.pop_back();
  }
}

bool HudRenderer::HitTestRect(f32 mx, f32 my, f32 x, f32 y, f32 w, f32 h) noexcept {
  return w > 0.0f && h > 0.0f && mx >= x && mx < (x + w) && my >= y && my < (y + h);
}

void HudRenderer::DrawRectOutline(f32 x, f32 y, f32 w, f32 h, f32 thickness,
                                  const glm::vec4 &color) {
  if (w <= 0.0f || h <= 0.0f || thickness <= 0.0f) {
    return;
  }

  if (thickness * 2.0f >= w || thickness * 2.0f >= h) {
    DrawRect(x, y, w, h, color);
    return;
  }

  /* Top and bottom horizontal bars span the full width. */
  DrawRect(x, y, w, thickness, color);
  DrawRect(x, y + h - thickness, w, thickness, color);

  /* Left and right vertical bars fit cleanly between top and bottom. */
  const f32 inner_h = h - 2.0f * thickness;
  DrawRect(x, y + thickness, thickness, inner_h, color);
  DrawRect(x + w - thickness, y + thickness, thickness, inner_h, color);
}

void HudRenderer::DrawCrosshair(f32 center_x, f32 center_y, f32 size, f32 gap, f32 thickness,
                                const glm::vec4 &color) {
  if (size <= 0.0f || thickness <= 0.0f) {
    return;
  }

  const f32 g = gap > 0.0f ? gap : 0.0f;
  const f32 half_t = thickness * 0.5f;

  /* Left, right, top, and bottom crosshair arms. */
  DrawRect(center_x - g - size, center_y - half_t, size, thickness, color);
  DrawRect(center_x + g, center_y - half_t, size, thickness, color);
  DrawRect(center_x - half_t, center_y - g - size, thickness, size, color);
  DrawRect(center_x - half_t, center_y + g, thickness, size, color);
}

void HudRenderer::DrawText(f32 x, f32 y, f32 scale, std::string_view text, const glm::vec4 &color) {
  if (scale <= 0.0f || text.empty()) {
    return;
  }

  f32 cursor_x = x;
  f32 cursor_y = y;

  for (const char ch : text) {
    if (ch == '\r') {
      continue;
    }
    if (ch == '\n') {
      cursor_x = x;
      cursor_y += kGlyphAdvanceY * scale;
      continue;
    }
    if (ch == '\t') {
      cursor_x += kGlyphAdvanceX * 4.0f * scale;
      continue;
    }

    const u8 code = static_cast<u8>(ch);
    const size_t glyph_idx = (code >= kFirstChar && code <= kLastChar)
                                 ? static_cast<size_t>(code - kFirstChar)
                                 : static_cast<size_t>('?' - kFirstChar);
    const auto &rows = kFont5x7[glyph_idx];

    for (u32 row = 0u; row < kGlyphHeight; ++row) {
      const u8 bits = rows[row];
      if (bits == 0u) {
        continue;
      }

      /* Merge horizontally adjacent lit pixels into a single quad per run. */
      u32 col = 0u;
      while (col < kGlyphWidth) {
        const u8 mask = static_cast<u8>(1u << (kGlyphWidth - 1u - col));
        if ((bits & mask) == 0u) {
          ++col;
          continue;
        }
        const u32 run_start = col;
        while (col < kGlyphWidth &&
               (bits & static_cast<u8>(1u << (kGlyphWidth - 1u - col))) != 0u) {
          ++col;
        }
        const u32 run_len = col - run_start;
        DrawRect(cursor_x + static_cast<f32>(run_start) * scale,
                 cursor_y + static_cast<f32>(row) * scale, static_cast<f32>(run_len) * scale, scale,
                 color);
      }
    }

    cursor_x += kGlyphAdvanceX * scale;
  }
}

void HudRenderer::DrawTextTtf(const HudFontAtlas &font, f32 x, f32 y, std::string_view text,
                              const glm::vec4 &color, f32 scale) {
  if (text.empty() || scale <= 0.0f || font.atlas_w == 0u || font.atlas_h == 0u ||
      font.texture_slot == 0u) {
    return;
  }

  const f32 line_step = ((font.line_height > 0.0f) ? font.line_height : font.pixel_height) * scale;
  const f32 space_adv = TtfSpaceAdvance(font) * scale;
  f32 cursor_x = x;
  f32 baseline_y = y + ((font.ascent > 0.0f) ? font.ascent : font.pixel_height) * scale;

  for (const char ch : text) {
    if (ch == '\r') {
      continue;
    }
    if (ch == '\n') {
      cursor_x = x;
      baseline_y += line_step;
      continue;
    }
    if (ch == '\t') {
      cursor_x += space_adv * 4.0f;
      continue;
    }

    const HudGlyphMetrics &g = TtfGlyph(font, ch);
    const f32 gw = g.x1 - g.x0;
    const f32 gh = g.y1 - g.y0;
    if (gw > 0.0f && gh > 0.0f) {
      EmitQuad(cursor_x + g.xoff * scale, baseline_y + g.yoff * scale, gw * scale, gh * scale,
               glm::vec2{g.u0, g.v0}, glm::vec2{g.u1, g.v1}, color, font.texture_slot,
               font.sampler_slot);
    }
    cursor_x += g.xadvance * scale;
  }
}

glm::vec2 HudRenderer::MeasureTextTtf(const HudFontAtlas &font, std::string_view text,
                                      f32 scale) noexcept {
  if (text.empty() || scale <= 0.0f) {
    return {0.0f, 0.0f};
  }
  const f32 line_step = (font.line_height > 0.0f) ? font.line_height : font.pixel_height;
  const f32 space_adv = TtfSpaceAdvance(font);
  f32 width = 0.0f;
  f32 cursor = 0.0f;
  u32 lines = 1u;
  for (const char ch : text) {
    if (ch == '\r') {
      continue;
    }
    if (ch == '\n') {
      cursor = 0.0f;
      ++lines;
      continue;
    }
    cursor += ch == '\t' ? space_adv * 4.0f : TtfGlyph(font, ch).xadvance;
    width = std::max(width, cursor);
  }
  return glm::vec2{width, line_step * static_cast<f32>(lines)} * scale;
}

std::span<const HudVertex> HudRenderer::Vertices() const {
  return std::span<const HudVertex>(vertices_);
}

std::span<const HudDrawBatch> HudRenderer::Batches() const noexcept {
  return std::span<const HudDrawBatch>(batches_);
}

u32 HudRenderer::QuadCount() const { return static_cast<u32>(vertices_.size() / 6u); }

bool HudRenderer::UploadAndDraw(rhi::RhiDevice &device, rhi::CommandEncoder &enc, u32 viewport_w,
                                u32 viewport_h) {
  if (vertices_.empty() || batches_.empty()) {
    return true;
  }
  if (!ui_pipeline_ || viewport_w == 0u || viewport_h == 0u) {
    return false;
  }

  auto vb_res = vertex_ring_.Upload(device, std::as_bytes(std::span<const HudVertex>(vertices_)),
                                    "HudVertexBuffer", kInitialBufferBytes);
  if (!vb_res || !(*vb_res)) {
    return false;
  }
  device_ = &device;

  HudBlend bound_blend = HudBlend::Alpha;
  if (!enc.BindPipeline(ui_pipeline_)) {
    return false;
  }
  if (!enc.BindVertexBuffer(0u, *vb_res, 0u)) {
    return false;
  }

  const f32 inv_w = 1.0f / static_cast<f32>(viewport_w);
  const f32 inv_h = 1.0f / static_cast<f32>(viewport_h);

  HudScissorRect active_scissor{};
  bool has_active_scissor = false;
  bool custom_scissor_applied = false;
  u32 last_tex_slot = 0xFFFFFFFFu;
  u32 last_samp_slot = 0xFFFFFFFFu;
  HudDrawMode last_mode = HudDrawMode::Rgba;
  f32 last_sdf_px_range = -1.0f;
  f32 last_sdf_edge = -1.0f;

  for (const HudDrawBatch &batch : batches_) {
    if (batch.vertex_count == 0u) {
      continue;
    }

    rhi::Scissor rhi_scissor{0, 0, viewport_w, viewport_h};
    if (batch.scissor.enabled) {
      const i64 x0 = std::clamp<i64>(batch.scissor.x, 0, static_cast<i64>(viewport_w));
      const i64 y0 = std::clamp<i64>(batch.scissor.y, 0, static_cast<i64>(viewport_h));
      const i64 x1 =
          std::clamp<i64>(static_cast<i64>(batch.scissor.x) + static_cast<i64>(batch.scissor.width),
                          0, static_cast<i64>(viewport_w));
      const i64 y1 = std::clamp<i64>(static_cast<i64>(batch.scissor.y) +
                                         static_cast<i64>(batch.scissor.height),
                                     0, static_cast<i64>(viewport_h));
      if (x1 <= x0 || y1 <= y0) {
        continue;
      }
      rhi_scissor = rhi::Scissor{static_cast<i32>(x0), static_cast<i32>(y0), static_cast<u32>(x1),
                                 static_cast<u32>(y1)};
    }

    if (!has_active_scissor || active_scissor != batch.scissor) {
      (void)enc.SetScissor(rhi_scissor);
      active_scissor = batch.scissor;
      has_active_scissor = true;
      if (batch.scissor.enabled) {
        custom_scissor_applied = true;
      }
    }

    if (batch.blend != bound_blend) {
      const rhi::PipelineHandle pipeline =
          batch.blend == HudBlend::Additive ? additive_pipeline_ : ui_pipeline_;
      if (!pipeline || !enc.BindPipeline(pipeline)) {
        return false;
      }
      bound_blend = batch.blend;
      last_tex_slot = 0xFFFFFFFFu;
    }

    if (batch.texture_slot != last_tex_slot || batch.sampler_slot != last_samp_slot ||
        batch.mode != last_mode || batch.sdf_px_range != last_sdf_px_range ||
        batch.sdf_edge != last_sdf_edge) {
      const UiPushConstants pc{
          .inv_viewport_x = inv_w,
          .inv_viewport_y = inv_h,
          .texture_slot = batch.texture_slot,
          .sampler_slot = batch.sampler_slot,
          .flags = static_cast<u32>(batch.mode) | (encode_srgb_ ? kUiFlagEncodeSrgb : 0u),
          .sdf_px_range = batch.sdf_px_range,
          .sdf_edge = batch.sdf_edge,
          .reserved = 0u,
      };
      if (!PushConstants(enc, pc)) {
        return false;
      }
      last_tex_slot = batch.texture_slot;
      last_samp_slot = batch.sampler_slot;
      last_mode = batch.mode;
      last_sdf_px_range = batch.sdf_px_range;
      last_sdf_edge = batch.sdf_edge;
    }

    if (!enc.Draw(batch.vertex_count, 1u, batch.first_vertex, 0u)) {
      return false;
    }
  }

  if (custom_scissor_applied) {
    (void)enc.SetScissor({0, 0, viewport_w, viewport_h});
  }

  return true;
}

void HudRenderer::Release(rhi::RhiDevice &device) noexcept {
  vertex_ring_.Shutdown(device);
  vertices_.clear();
  batches_.clear();
  scissor_stack_.clear();
  gfx::DestroyHandle(device, ui_pipeline_);
  gfx::DestroyHandle(device, additive_pipeline_);
  gfx::DestroyHandle(device, ui_vs_);
  gfx::DestroyHandle(device, ui_fs_);
  output_format_ = rhi::Format::UNKNOWN;
  device_ = nullptr;
}

void HudRenderer::Destroy() noexcept {
  if (device_ != nullptr) {
    Release(*device_);
  }
}

VoidResult HudRenderer::RebuildPipeline(rhi::RhiDevice &device, rhi::Format output_format) {
  gfx::DestroyHandle(device, ui_pipeline_);
  gfx::DestroyHandle(device, additive_pipeline_);
  if (!ui_vs_ || !ui_fs_ || output_format == rhi::Format::UNKNOWN) {
    return {};
  }

  const std::array<rhi::Format, 1> color_fmts = {output_format};
  rhi::InputLayout layout{};
  layout.stride = sizeof(HudVertex);
  layout.elements = {
      {.semantic_name = "POSITION", .aligned_offset = 0u, .format = rhi::Format::R32G32_FLOAT},
      {.semantic_name = "TEXCOORD0", .aligned_offset = 8u, .format = rhi::Format::R32G32_FLOAT},
      {.semantic_name = "COLOR", .aligned_offset = 16u, .format = rhi::Format::R8G8B8A8_UNORM},
  };
  const std::array<u32, 1> strides = {sizeof(HudVertex)};

  rhi::GraphicsPipelineDesc pdesc{};
  pdesc.vertex = ui_vs_;
  pdesc.fragment = ui_fs_;
  pdesc.vertex_entry = "vertexMain";
  pdesc.fragment_entry = "fragmentMain";
  pdesc.color_formats = color_fmts;
  pdesc.depth_format = rhi::Format::UNKNOWN;
  pdesc.topology = rhi::PrimitiveTopology::TRIANGLELIST;
  pdesc.input_layout = layout;
  pdesc.vertex_binding_strides = strides;
  pdesc.rasterizer.cull_mode = rhi::CullMode::NONE;
  pdesc.front_face = rhi::FrontFace::CounterClockwise;
  pdesc.depth_stencil.depth_enable = false;
  pdesc.depth_stencil.depth_write_mask = false;
  pdesc.blend.render_target[0].blend_enable = true;
  pdesc.blend.render_target[0].src_blend = rhi::BlendFactor::SRC_ALPHA;
  pdesc.blend.render_target[0].dst_blend = rhi::BlendFactor::INV_SRC_ALPHA;
  pdesc.blend.render_target[0].blend_op = rhi::BlendOp::ADD;
  pdesc.blend.render_target[0].src_blend_alpha = rhi::BlendFactor::ONE;
  pdesc.blend.render_target[0].dst_blend_alpha = rhi::BlendFactor::INV_SRC_ALPHA;
  pdesc.blend.render_target[0].blend_op_alpha = rhi::BlendOp::ADD;
  pdesc.debug_name = "HudRendererQuad";

  auto pipe_res = device.CreateGraphicsPipeline(pdesc);
  if (!pipe_res) {
    return std::unexpected(pipe_res.error());
  }
  ui_pipeline_ = *pipe_res;

  pdesc.blend.render_target[0].dst_blend = rhi::BlendFactor::ONE;
  pdesc.blend.render_target[0].dst_blend_alpha = rhi::BlendFactor::ONE;
  pdesc.debug_name = "HudRendererAdditive";
  auto additive_res = device.CreateGraphicsPipeline(pdesc);
  if (!additive_res) {
    return std::unexpected(additive_res.error());
  }
  additive_pipeline_ = *additive_res;
  output_format_ = output_format;
  return {};
}

Result<HudRenderer> HudRenderer::Create(rhi::RhiDevice &device, const Assets &assets,
                                        const HudDesc &desc) {
  HudRenderer hud;
  if (auto r = hud.Init(device, assets, desc); !r) {
    return std::unexpected(r.error());
  }
  return hud;
}

VoidResult HudRenderer::Init(rhi::RhiDevice &device, const Assets &assets, const HudDesc &desc) {
  auto vs_res = LoadShaderModule(device, assets, "assets/shaders/ui_quad.vertex",
                                 rhi::ShaderStage::Vertex, sizeof(UiPushConstants));
  if (!vs_res) {
    return std::unexpected(vs_res.error());
  }
  auto fs_res = LoadShaderModule(device, assets, "assets/shaders/ui_quad.fragment",
                                 rhi::ShaderStage::Fragment, sizeof(UiPushConstants));
  if (!fs_res) {
    (void)device.Destroy(*vs_res);
    return std::unexpected(fs_res.error());
  }
  ui_vs_ = *vs_res;
  ui_fs_ = *fs_res;
  device_ = &device;
  encode_srgb_ = desc.encode_srgb;
  return RebuildPipeline(device, desc.output_format);
}

VoidResult HudRenderer::SetOutputFormat(rhi::RhiDevice &device, rhi::Format output_format) {
  if (output_format == output_format_ && ui_pipeline_) {
    return {};
  }
  return RebuildPipeline(device, output_format);
}

VoidResult HudRenderer::ReloadShader(rhi::RhiDevice &device, rhi::ShaderStage stage,
                                     rhi::ShaderHandle new_shader) {
  if (!new_shader) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "HudRenderer::ReloadShader: empty shader"});
  }
  if (stage == rhi::ShaderStage::Vertex) {
    const rhi::ShaderHandle old = ui_vs_;
    ui_vs_ = new_shader;
    if (auto r = RebuildPipeline(device, output_format_); !r) {
      ui_vs_ = old;
      (void)RebuildPipeline(device, output_format_);
      return r;
    }
    if (old) {
      (void)device.Destroy(old);
    }
    return {};
  }
  if (stage == rhi::ShaderStage::Fragment) {
    const rhi::ShaderHandle old = ui_fs_;
    ui_fs_ = new_shader;
    if (auto r = RebuildPipeline(device, output_format_); !r) {
      ui_fs_ = old;
      (void)RebuildPipeline(device, output_format_);
      return r;
    }
    if (old) {
      (void)device.Destroy(old);
    }
    return {};
  }
  return std::unexpected(
      Error{ErrorCategory::InvalidArgument, "HudRenderer::ReloadShader: unsupported stage"});
}

void HudRenderer::DrawTextLayout(const FontAtlas &atlas, const text::TextLayout &layout, f32 x,
                                 f32 y, const glm::vec4 &color, f32 sdf_px_range, f32 sdf_edge) {
  const u32 sampler_slot = atlas.SamplerSlot();
  for (const text::GlyphPlacement &gp : layout.glyphs) {
    if (!gp.has_bitmap || gp.w <= 0.0f || gp.h <= 0.0f) {
      continue;
    }
    const u32 tex_slot = atlas.PageTextureSlot(gp.page_index);
    if (tex_slot == 0u || sampler_slot == 0u) {
      continue;
    }
    const HudDrawMode mode = gp.is_sdf ? HudDrawMode::SdfR8 : HudDrawMode::AlphaMaskR8;
    EmitQuad(x + gp.x, y + gp.y, gp.w, gp.h, glm::vec2{gp.u0, gp.v0}, glm::vec2{gp.u1, gp.v1},
             color, tex_slot, sampler_slot, mode, sdf_px_range, sdf_edge);
  }
}

void HudRenderer::DrawUnicodeText(FontAtlas &atlas, f32 x, f32 y, std::string_view utf8,
                                  const glm::vec4 &color, const text::TextLayoutConfig &cfg) {
  const text::TextLayout layout = text::LayoutText(atlas, utf8, cfg);
  DrawTextLayout(atlas, layout, x, y, color, static_cast<f32>(atlas.Config().sdf_padding), 0.5f);
}

GraphHandle HudRenderer::AddToGraph(FrameBuilder &frame, const HudInput &input) {
  const GraphHandle target = input.target;
  if (frame.IsSkipped() || !IsValid() || !target.IsValid()) {
    return {};
  }
  bool flushed = false;
  if (input.font_atlas != nullptr && input.font_uploader != nullptr &&
      input.font_atlas->HasDirtyRects()) {
    flushed = input.font_atlas->AddFlushPass(frame, *input.font_uploader,
                                             input.font_flush_pass_name, input.after_pass);
  }
  if (QuadCount() == 0u) {
    return target;
  }
  PassBuilder pass = frame.AddPass(input.pass_name, rhi::QueueType::Graphics);
  if (flushed) {
    pass.After(input.font_flush_pass_name);
  } else if (!input.after_pass.empty()) {
    pass.After(input.after_pass);
  }
  pass.Write(target, rhi::ImageLayout::ColorAttachment, rhi::PipelineStage::ColorOutput)
      .SideEffect(true)
      .Execute([this, target](RenderPassCtx &ctx) -> VoidResult {
        const rhi::TextureHandle dst_tex = ctx.Texture(target);
        if (!dst_tex) {
          return {};
        }
        const rhi::Format dst_fmt = ctx.TextureFormat(target);
        if (dst_fmt != rhi::Format::UNKNOWN) {
          if (auto r = SetOutputFormat(ctx.device, dst_fmt); !r) {
            return r;
          }
        }
        const rhi::RenderingAttachment att{
            .texture = dst_tex,
            .layout = rhi::ImageLayout::ColorAttachment,
            .load = rhi::LoadOp::LOAD,
            .store = rhi::StoreOp::STORE,
        };
        const std::array<rhi::RenderingAttachment, 1> colors = {att};
        if (auto r = ctx.encoder.BeginRendering(
                {.width = ctx.width, .height = ctx.height, .colors = colors});
            !r) {
          return r;
        }
        (void)ctx.encoder.SetViewport(
            {0.0f, 0.0f, static_cast<f32>(ctx.width), static_cast<f32>(ctx.height), 0.0f, 1.0f});
        (void)ctx.encoder.SetScissor({0, 0, ctx.width, ctx.height});
        const bool drawn = UploadAndDraw(ctx.device, ctx.encoder, ctx.width, ctx.height);
        MOSAIC_TRY(ctx.encoder.EndRendering());
        return drawn ? VoidResult{}
                     : std::unexpected(Error{ErrorCategory::DeviceFailure,
                                             "HudRenderer: recording the draw failed"});
      });
  return target;
}

} /* namespace mosaic::gfx */
