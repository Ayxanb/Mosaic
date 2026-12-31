#include <mosaic/gfx/font_atlas.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <utility>

#include <mosaic/gfx/staging_uploader.hpp>
#include <mosaic/rhi/rhi_device.hpp>

#include "checked_truetype.hpp"

namespace mosaic::gfx {

namespace {

constexpr u32 kMinPageDim = 64u;
constexpr u32 kMaxPageDim = 8192u;
constexpr u32 kFallbackGlyphW = 5u;
constexpr u32 kFallbackGlyphH = 7u;

/* Compact 5x7 uppercase/ASCII bitmap fallback (rows 0..6, bits 4..0 left-to-right). */
[[nodiscard]] std::array<u8, 7> FallbackRowsForCodepoint(u32 cp) noexcept {
  if (cp >= 'a' && cp <= 'z') {
    cp = cp - 'a' + 'A';
  }
  switch (cp) {
  case ' ':
    return {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
  case '!':
    return {0x04, 0x04, 0x04, 0x04, 0x04, 0x00, 0x04};
  case '"':
    return {0x0A, 0x0A, 0x00, 0x00, 0x00, 0x00, 0x00};
  case '#':
    return {0x0A, 0x1F, 0x0A, 0x0A, 0x1F, 0x0A, 0x00};
  case '$':
    return {0x04, 0x0F, 0x14, 0x0E, 0x05, 0x1E, 0x04};
  case '%':
    return {0x19, 0x1A, 0x04, 0x04, 0x0B, 0x13, 0x00};
  case '&':
    return {0x0C, 0x12, 0x14, 0x08, 0x15, 0x12, 0x0D};
  case '\'':
    return {0x04, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00};
  case '(':
    return {0x02, 0x04, 0x08, 0x08, 0x08, 0x04, 0x02};
  case ')':
    return {0x08, 0x04, 0x02, 0x02, 0x02, 0x04, 0x08};
  case '*':
    return {0x04, 0x15, 0x0E, 0x15, 0x04, 0x00, 0x00};
  case '+':
    return {0x00, 0x04, 0x04, 0x1F, 0x04, 0x04, 0x00};
  case ',':
    return {0x00, 0x00, 0x00, 0x00, 0x04, 0x04, 0x08};
  case '-':
    return {0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00};
  case '.':
    return {0x00, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x0C};
  case '/':
    return {0x01, 0x02, 0x04, 0x08, 0x10, 0x00, 0x00};
  case '0':
    return {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E};
  case '1':
    return {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E};
  case '2':
    return {0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F};
  case '3':
    return {0x1E, 0x01, 0x01, 0x0E, 0x01, 0x01, 0x1E};
  case '4':
    return {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02};
  case '5':
    return {0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E};
  case '6':
    return {0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E};
  case '7':
    return {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08};
  case '8':
    return {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E};
  case '9':
    return {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C};
  case ':':
    return {0x00, 0x0C, 0x0C, 0x00, 0x0C, 0x0C, 0x00};
  case ';':
    return {0x00, 0x04, 0x04, 0x00, 0x04, 0x04, 0x08};
  case '<':
    return {0x02, 0x04, 0x08, 0x10, 0x08, 0x04, 0x02};
  case '=':
    return {0x00, 0x00, 0x1F, 0x00, 0x1F, 0x00, 0x00};
  case '>':
    return {0x08, 0x04, 0x02, 0x01, 0x02, 0x04, 0x08};
  case '?':
    return {0x0E, 0x11, 0x01, 0x02, 0x04, 0x00, 0x04};
  case 'A':
    return {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11};
  case 'B':
    return {0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E};
  case 'C':
    return {0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E};
  case 'D':
    return {0x1C, 0x12, 0x11, 0x11, 0x11, 0x12, 0x1C};
  case 'E':
    return {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F};
  case 'F':
    return {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10};
  case 'G':
    return {0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F};
  case 'H':
    return {0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11};
  case 'I':
    return {0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E};
  case 'J':
    return {0x07, 0x02, 0x02, 0x02, 0x02, 0x12, 0x0C};
  case 'K':
    return {0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11};
  case 'L':
    return {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F};
  case 'M':
    return {0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11};
  case 'N':
    return {0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11};
  case 'O':
    return {0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E};
  case 'P':
    return {0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10};
  case 'Q':
    return {0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D};
  case 'R':
    return {0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11};
  case 'S':
    return {0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E};
  case 'T':
    return {0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04};
  case 'U':
    return {0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E};
  case 'V':
    return {0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04};
  case 'W':
    return {0x11, 0x11, 0x11, 0x15, 0x15, 0x1B, 0x11};
  case 'X':
    return {0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11};
  case 'Y':
    return {0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04};
  case 'Z':
    return {0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F};
  case '[':
    return {0x0E, 0x08, 0x08, 0x08, 0x08, 0x08, 0x0E};
  case '\\':
    return {0x10, 0x08, 0x04, 0x02, 0x01, 0x00, 0x00};
  case ']':
    return {0x0E, 0x02, 0x02, 0x02, 0x02, 0x02, 0x0E};
  case '_':
    return {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F};
  default:
    /* Hollow box tofu glyph for non-ASCII fallback codepoints. */
    return {0x1F, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1F};
  }
}

[[nodiscard]] FontAtlasConfig SanitizeConfig(FontAtlasConfig cfg) noexcept {
  cfg.page_width = std::clamp(cfg.page_width, kMinPageDim, kMaxPageDim);
  cfg.page_height = std::clamp(cfg.page_height, kMinPageDim, kMaxPageDim);
  cfg.max_pages = std::max(1u, cfg.max_pages);
  cfg.glyph_padding = std::min(cfg.glyph_padding, 16u);
  cfg.sdf_padding = std::clamp(cfg.sdf_padding, 1u, 16u);
  if (cfg.sdf_pixel_dist_scale <= 0.0f) {
    cfg.sdf_pixel_dist_scale = 32.0f;
  }
  return cfg;
}

/* Whether a glyph can go on a page at all, before anything is allocated for it. */
[[nodiscard]] bool FitsPage(const truetype::GlyphExtent &glyph, const FontAtlasConfig &cfg) {
  if (glyph.width == 0)
    return true;
  const bool is_sdf = cfg.mode == FontRenderMode::Sdf;
  const i64 field = is_sdf ? 2 * static_cast<i64>(cfg.sdf_padding) : 0;
  const i64 width = glyph.width + field;
  const i64 height = glyph.height + field;
  const i64 border = 2 * static_cast<i64>(cfg.glyph_padding);
  if (width + border > cfg.page_width || height + border > cfg.page_height)
    return false;
  /* The distance field measures every pixel against every point, at up to 25 ns each. */
  constexpr i64 kMaxSdfWork = i64{1} << 26;
  return !is_sdf || width * height <= kMaxSdfWork / std::max(1u, glyph.cost);
}

[[nodiscard]] u32 QuantizePhysicalSize(f32 pixel_size, f32 dpi_scale) noexcept {
  const f32 phys = std::max(1.0f, pixel_size) * std::max(0.25f, dpi_scale);
  return std::max(1u, static_cast<u32>(std::lround(phys * 4.0f)));
}

[[nodiscard]] std::vector<u8> RasterizeFallbackBitmap(u32 cp, f32 physical_px, u32 &out_w,
                                                      u32 &out_h) {
  const u32 scale = std::max(1u, static_cast<u32>(std::lround(physical_px / 7.0f)));
  out_w = kFallbackGlyphW * scale;
  out_h = kFallbackGlyphH * scale;
  std::vector<u8> bmp(static_cast<size_t>(out_w) * static_cast<size_t>(out_h), 0u);
  const auto rows = FallbackRowsForCodepoint(cp);
  for (u32 gy = 0u; gy < kFallbackGlyphH; ++gy) {
    const u8 bits = rows[gy];
    for (u32 gx = 0u; gx < kFallbackGlyphW; ++gx) {
      if ((bits & (1u << (4u - gx))) == 0u) {
        continue;
      }
      for (u32 sy = 0u; sy < scale; ++sy) {
        for (u32 sx = 0u; sx < scale; ++sx) {
          const u32 px = gx * scale + sx;
          const u32 py = gy * scale + sy;
          bmp[static_cast<size_t>(py) * out_w + px] = 255u;
        }
      }
    }
  }
  return bmp;
}

/* Brute-force small-glyph signed distance transform for fallback SDF mode. */
[[nodiscard]] std::vector<u8> BitmapToSdf(const std::vector<u8> &src, u32 sw, u32 sh, u32 pad,
                                          u8 onedge, f32 dist_scale, u32 &out_w, u32 &out_h) {
  out_w = sw + pad * 2u;
  out_h = sh + pad * 2u;
  std::vector<u8> sdf(static_cast<size_t>(out_w) * static_cast<size_t>(out_h), 0u);
  for (u32 y = 0u; y < out_h; ++y) {
    for (u32 x = 0u; x < out_w; ++x) {
      const i32 sx = static_cast<i32>(x) - static_cast<i32>(pad);
      const i32 sy = static_cast<i32>(y) - static_cast<i32>(pad);
      const bool inside = sx >= 0 && sy >= 0 && sx < static_cast<i32>(sw) &&
                          sy < static_cast<i32>(sh) &&
                          src[static_cast<size_t>(sy) * sw + static_cast<size_t>(sx)] >= 128u;
      f32 min_d2 = std::numeric_limits<f32>::max();
      for (i32 ny = -static_cast<i32>(pad); ny < static_cast<i32>(sh + pad); ++ny) {
        for (i32 nx = -static_cast<i32>(pad); nx < static_cast<i32>(sw + pad); ++nx) {
          const bool n_inside = nx >= 0 && ny >= 0 && nx < static_cast<i32>(sw) &&
                                ny < static_cast<i32>(sh) &&
                                src[static_cast<size_t>(ny) * sw + static_cast<size_t>(nx)] >= 128u;
          if (n_inside != inside) {
            const f32 dx = static_cast<f32>(nx - sx);
            const f32 dy = static_cast<f32>(ny - sy);
            const f32 d2 = dx * dx + dy * dy;
            if (d2 < min_d2) {
              min_d2 = d2;
            }
          }
        }
      }
      const f32 dist =
          (min_d2 < std::numeric_limits<f32>::max()) ? std::sqrt(min_d2) : static_cast<f32>(pad);
      const f32 signed_d = inside ? dist : -dist;
      const f32 encoded = static_cast<f32>(onedge) + signed_d * dist_scale;
      sdf[static_cast<size_t>(y) * out_w + x] =
          static_cast<u8>(std::clamp(std::lround(encoded), 0L, 255L));
    }
  }
  return sdf;
}

} /* namespace */

FontAtlas::FontAtlas(FontAtlas &&other) noexcept
    : config_(other.config_), ttf_storage_(std::move(other.ttf_storage_)),
      ttf_info_blob_(std::move(other.ttf_info_blob_)),
      has_ttf_(std::exchange(other.has_ttf_, false)),
      ttf_ascent_(std::exchange(other.ttf_ascent_, 0)),
      ttf_descent_(std::exchange(other.ttf_descent_, 0)),
      ttf_line_gap_(std::exchange(other.ttf_line_gap_, 0)),
      device_(std::exchange(other.device_, nullptr)),
      sampler_(std::exchange(other.sampler_, rhi::SamplerHandle{})),
      sampler_slot_(std::exchange(other.sampler_slot_, 0u)), pages_(std::move(other.pages_)),
      glyph_map_(std::move(other.glyph_map_)), dirty_rects_(std::move(other.dirty_rects_)),
      upload_scratch_(std::move(other.upload_scratch_)) {
  if (has_ttf_ && !ttf_storage_.empty() && ttf_info_blob_.size() == sizeof(stbtt_fontinfo)) {
    auto *info = reinterpret_cast<stbtt_fontinfo *>(ttf_info_blob_.data());
    info->data = ttf_storage_.data();
  }
}

FontAtlas &FontAtlas::operator=(FontAtlas &&other) noexcept {
  if (this != &other) {
    Shutdown();
    config_ = other.config_;
    ttf_storage_ = std::move(other.ttf_storage_);
    ttf_info_blob_ = std::move(other.ttf_info_blob_);
    has_ttf_ = std::exchange(other.has_ttf_, false);
    ttf_ascent_ = std::exchange(other.ttf_ascent_, 0);
    ttf_descent_ = std::exchange(other.ttf_descent_, 0);
    ttf_line_gap_ = std::exchange(other.ttf_line_gap_, 0);
    device_ = std::exchange(other.device_, nullptr);
    sampler_ = std::exchange(other.sampler_, rhi::SamplerHandle{});
    sampler_slot_ = std::exchange(other.sampler_slot_, 0u);
    pages_ = std::move(other.pages_);
    glyph_map_ = std::move(other.glyph_map_);
    dirty_rects_ = std::move(other.dirty_rects_);
    upload_scratch_ = std::move(other.upload_scratch_);
    if (has_ttf_ && !ttf_storage_.empty() && ttf_info_blob_.size() == sizeof(stbtt_fontinfo)) {
      auto *info = reinterpret_cast<stbtt_fontinfo *>(ttf_info_blob_.data());
      info->data = ttf_storage_.data();
    }
  }
  return *this;
}

FontAtlas::~FontAtlas() noexcept { Shutdown(); }

Result<FontAtlas> FontAtlas::CreateFromTtfMemory(std::span<const u8> ttf_bytes,
                                                 const FontAtlasConfig &cfg) {
  if (ttf_bytes.empty()) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "FontAtlas::CreateFromTtfMemory: empty font data"});
  }
  if (ttf_bytes.size() > truetype::kMaxFontBytes) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                 "FontAtlas::CreateFromTtfMemory: font exceeds the size limit"});
  }
  FontAtlas atlas;
  atlas.config_ = SanitizeConfig(cfg);
  atlas.ttf_storage_.reserve(ttf_bytes.size() + truetype::kPaddingBytes);
  atlas.ttf_storage_.assign(ttf_bytes.begin(), ttf_bytes.end());
  atlas.ttf_storage_.resize(ttf_bytes.size() + truetype::kPaddingBytes, 0u);
  atlas.ttf_info_blob_.resize(sizeof(stbtt_fontinfo), 0u);
  auto *info = reinterpret_cast<stbtt_fontinfo *>(atlas.ttf_info_blob_.data());
  MOSAIC_TRY(truetype::InitFont(*info, atlas.ttf_storage_));
  stbtt_GetFontVMetrics(info, &atlas.ttf_ascent_, &atlas.ttf_descent_, &atlas.ttf_line_gap_);
  atlas.has_ttf_ = true;
  return atlas;
}

FontAtlas FontAtlas::CreateBuiltinFallback(const FontAtlasConfig &cfg) {
  FontAtlas atlas;
  atlas.config_ = SanitizeConfig(cfg);
  atlas.has_ttf_ = false;
  return atlas;
}

VoidResult FontAtlas::EnsureSampler(rhi::RhiDevice &device) {
  if (sampler_ && sampler_slot_ != 0u) {
    return {};
  }
  rhi::SamplerDesc sdesc{};
  sdesc.filter = rhi::FilterMode::BILINEAR;
  sdesc.address_u = rhi::TextureAddressMode::CLAMP;
  sdesc.address_v = rhi::TextureAddressMode::CLAMP;
  sdesc.address_w = rhi::TextureAddressMode::CLAMP;
  sdesc.debug_name = "FontAtlasSampler";
  auto s_res = device.CreateSampler(sdesc);
  if (!s_res) {
    return std::unexpected(s_res.error());
  }
  auto slot_res = device.GetBindlessIndex(*s_res, rhi::DescriptorTable::Sampler);
  if (!slot_res) {
    (void)device.Destroy(*s_res);
    return std::unexpected(slot_res.error());
  }
  sampler_ = *s_res;
  sampler_slot_ = *slot_res;
  return {};
}

VoidResult FontAtlas::EnsurePageGpu(rhi::RhiDevice &device, u32 page_index) {
  if (page_index >= pages_.size()) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "FontAtlas::EnsurePageGpu: page out of range"});
  }
  Page &page = pages_[page_index];
  if (page.texture && page.texture_slot != 0u) {
    return {};
  }
  rhi::TextureDesc tdesc{};
  tdesc.format = rhi::Format::R8_UNORM;
  tdesc.width = config_.page_width;
  tdesc.height = config_.page_height;
  tdesc.depth = 1u;
  tdesc.mip_levels = 1u;
  tdesc.array_layers = 1u;
  tdesc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDestination;
  tdesc.debug_name = "FontAtlasPage";
  auto t_res = device.CreateTexture(tdesc);
  if (!t_res) {
    return std::unexpected(t_res.error());
  }
  auto slot_res = device.GetBindlessIndex(*t_res, rhi::DescriptorTable::SampledImage);
  if (!slot_res) {
    (void)device.Destroy(*t_res);
    return std::unexpected(slot_res.error());
  }
  page.texture = *t_res;
  page.texture_slot = *slot_res;
  page.gpu_initialized = false;
  return {};
}

VoidResult FontAtlas::BindDevice(rhi::RhiDevice &device) {
  if (device_ != nullptr && device_ != &device) {
    Release(*device_);
  }
  device_ = &device;
  MOSAIC_TRY(EnsureSampler(device));
  for (u32 i = 0u; i < pages_.size(); ++i) {
    MOSAIC_TRY(EnsurePageGpu(device, i));
  }
  return {};
}

FontMetrics FontAtlas::Metrics(f32 pixel_size, f32 dpi_scale) const noexcept {
  const f32 logical_px = std::max(1.0f, pixel_size);
  const f32 eff_dpi = std::max(0.25f, dpi_scale);
  if (has_ttf_ && ttf_info_blob_.size() == sizeof(stbtt_fontinfo)) {
    const auto *info = reinterpret_cast<const stbtt_fontinfo *>(ttf_info_blob_.data());
    const f32 scale = stbtt_ScaleForPixelHeight(info, logical_px * eff_dpi) / eff_dpi;
    const f32 ascent = static_cast<f32>(ttf_ascent_) * scale;
    const f32 descent = static_cast<f32>(-ttf_descent_) * scale;
    const f32 gap = static_cast<f32>(ttf_line_gap_) * scale;
    return FontMetrics{
        .ascent = ascent,
        .descent = descent,
        .line_gap = gap,
        .line_height = std::max(logical_px, ascent + descent + gap),
    };
  }
  const f32 ascent = logical_px * 0.85f;
  const f32 descent = logical_px * 0.15f;
  const f32 gap = logical_px * 0.15f;
  return FontMetrics{
      .ascent = ascent,
      .descent = descent,
      .line_gap = gap,
      .line_height = ascent + descent + gap,
  };
}

f32 FontAtlas::Kerning(u32 cp_left, u32 cp_right, f32 pixel_size, f32 dpi_scale) const noexcept {
  if (!has_ttf_ || cp_left == 0u || cp_right == 0u ||
      ttf_info_blob_.size() != sizeof(stbtt_fontinfo)) {
    return 0.0f;
  }
  const auto *info = reinterpret_cast<const stbtt_fontinfo *>(ttf_info_blob_.data());
  const f32 eff_dpi = std::max(0.25f, dpi_scale);
  const f32 scale = stbtt_ScaleForPixelHeight(info, std::max(1.0f, pixel_size) * eff_dpi) / eff_dpi;
  const int kern = stbtt_GetGlyphKernAdvance(info, truetype::FindGlyph(*info, cp_left),
                                             truetype::FindGlyph(*info, cp_right));
  return static_cast<f32>(kern) * scale;
}

bool FontAtlas::AllocateRect(u32 w, u32 h, u32 &out_page, u32 &out_x, u32 &out_y) {
  const u32 pad = config_.glyph_padding;
  const u32 alloc_w = w + pad;
  const u32 alloc_h = h + pad;
  if (alloc_w + pad > config_.page_width || alloc_h + pad > config_.page_height) {
    return false;
  }
  for (u32 i = 0u; i < pages_.size(); ++i) {
    Page &p = pages_[i];
    if (p.cursor_x + alloc_w <= config_.page_width && p.cursor_y + alloc_h <= config_.page_height) {
      out_page = i;
      out_x = p.cursor_x;
      out_y = p.cursor_y;
      p.cursor_x += alloc_w;
      p.shelf_height = std::max(p.shelf_height, alloc_h);
      return true;
    }
    const u32 next_y = p.cursor_y + p.shelf_height;
    if (pad + alloc_w <= config_.page_width && next_y + alloc_h <= config_.page_height) {
      p.cursor_x = pad + alloc_w;
      p.cursor_y = next_y;
      p.shelf_height = alloc_h;
      out_page = i;
      out_x = pad;
      out_y = next_y;
      return true;
    }
  }
  if (pages_.size() >= config_.max_pages) {
    return false;
  }
  Page new_page{};
  new_page.pixels.assign(static_cast<size_t>(config_.page_width) * config_.page_height, 0u);
  new_page.cursor_x = pad + alloc_w;
  new_page.cursor_y = pad;
  new_page.shelf_height = alloc_h;
  const u32 idx = static_cast<u32>(pages_.size());
  pages_.push_back(std::move(new_page));
  if (device_ != nullptr) {
    (void)EnsureSampler(*device_);
    (void)EnsurePageGpu(*device_, idx);
  }
  out_page = idx;
  out_x = pad;
  out_y = pad;
  return true;
}

const GlyphEntry *FontAtlas::ResolveGlyph(u32 codepoint, f32 pixel_size, f32 dpi_scale) {
  const f32 logical_px = std::max(1.0f, pixel_size);
  const f32 eff_dpi = std::max(0.25f, dpi_scale);
  const u32 size_q = QuantizePhysicalSize(logical_px, eff_dpi);
  const GlyphKey key{.codepoint = codepoint, .pixel_size_q = size_q};
  if (auto it = glyph_map_.find(key); it != glyph_map_.end()) {
    return &it->second;
  }

  const f32 physical_px = static_cast<f32>(size_q) * 0.25f;
  GlyphEntry entry{};
  entry.is_sdf = (config_.mode == FontRenderMode::Sdf);

  std::vector<u8> bitmap{};
  u32 bmp_w = 0u;
  u32 bmp_h = 0u;

  if (has_ttf_ && ttf_info_blob_.size() == sizeof(stbtt_fontinfo)) {
    const auto *info = reinterpret_cast<const stbtt_fontinfo *>(ttf_info_blob_.data());
    const f32 scale = stbtt_ScaleForPixelHeight(info, physical_px);
    const int glyph = truetype::FindGlyph(*info, codepoint);
    int advance_w = 0;
    int lsb = 0;
    stbtt_GetGlyphHMetrics(info, glyph, &advance_w, &lsb);
    entry.advance = (static_cast<f32>(advance_w) * scale) / eff_dpi;

    const auto extent =
        truetype::CheckGlyph(*info, ttf_storage_.size() - truetype::kPaddingBytes, glyph, scale);
    const bool is_sdf = config_.mode == FontRenderMode::Sdf;
    if (!extent || !FitsPage(*extent, config_)) {
      return nullptr;
    }
    const bool drawn = extent->width > 0;

    int w = 0;
    int h = 0;
    int xoff = 0;
    int yoff = 0;
    unsigned char *raw = nullptr;
    if (drawn && is_sdf) {
      raw = stbtt_GetGlyphSDF(info, scale, glyph, static_cast<int>(config_.sdf_padding),
                              config_.sdf_onedge_value, config_.sdf_pixel_dist_scale, &w, &h, &xoff,
                              &yoff);
    } else if (drawn) {
      raw = stbtt_GetGlyphBitmap(info, 0.0f, scale, glyph, &w, &h, &xoff, &yoff);
    }
    if (raw != nullptr && w > 0 && h > 0) {
      bmp_w = static_cast<u32>(w);
      bmp_h = static_cast<u32>(h);
      bitmap.assign(raw, raw + static_cast<size_t>(bmp_w) * bmp_h);
      entry.bearing_x = static_cast<f32>(xoff) / eff_dpi;
      entry.bearing_y = static_cast<f32>(yoff) / eff_dpi;
      entry.logical_width = static_cast<f32>(bmp_w) / eff_dpi;
      entry.logical_height = static_cast<f32>(bmp_h) / eff_dpi;
      entry.has_bitmap = true;
    }
    if (raw != nullptr) {
      if (is_sdf) {
        stbtt_FreeSDF(raw, nullptr);
      } else {
        stbtt_FreeBitmap(raw, nullptr);
      }
    }
  } else {
    const f32 char_advance = logical_px * (6.0f / 7.0f);
    entry.advance = char_advance;
    if (codepoint != ' ' && codepoint != '\t' && codepoint != '\n' && codepoint != '\r') {
      u32 raw_w = 0u;
      u32 raw_h = 0u;
      auto raw_bmp = RasterizeFallbackBitmap(codepoint, physical_px, raw_w, raw_h);
      if (config_.mode == FontRenderMode::Sdf) {
        bitmap = BitmapToSdf(raw_bmp, raw_w, raw_h, config_.sdf_padding, config_.sdf_onedge_value,
                             config_.sdf_pixel_dist_scale, bmp_w, bmp_h);
        entry.bearing_x = -static_cast<f32>(config_.sdf_padding) / eff_dpi;
        entry.bearing_y =
            -(static_cast<f32>(raw_h) + static_cast<f32>(config_.sdf_padding)) / eff_dpi;
      } else {
        bitmap = std::move(raw_bmp);
        bmp_w = raw_w;
        bmp_h = raw_h;
        entry.bearing_x = 0.0f;
        entry.bearing_y = -static_cast<f32>(bmp_h) / eff_dpi;
      }
      entry.logical_width = static_cast<f32>(bmp_w) / eff_dpi;
      entry.logical_height = static_cast<f32>(bmp_h) / eff_dpi;
      entry.has_bitmap = (bmp_w > 0u && bmp_h > 0u);
    }
  }

  if (entry.has_bitmap) {
    u32 page_idx = 0u;
    u32 ax = 0u;
    u32 ay = 0u;
    if (!AllocateRect(bmp_w, bmp_h, page_idx, ax, ay)) {
      return nullptr;
    }
    Page &page = pages_[page_idx];
    for (u32 row = 0u; row < bmp_h; ++row) {
      std::memcpy(page.pixels.data() + static_cast<size_t>(ay + row) * config_.page_width + ax,
                  bitmap.data() + static_cast<size_t>(row) * bmp_w, bmp_w);
    }
    entry.page_index = page_idx;
    entry.atlas_x = ax;
    entry.atlas_y = ay;
    entry.width = bmp_w;
    entry.height = bmp_h;
    const f32 inv_pw = 1.0f / static_cast<f32>(config_.page_width);
    const f32 inv_ph = 1.0f / static_cast<f32>(config_.page_height);
    entry.u0 = static_cast<f32>(ax) * inv_pw;
    entry.v0 = static_cast<f32>(ay) * inv_ph;
    entry.u1 = static_cast<f32>(ax + bmp_w) * inv_pw;
    entry.v1 = static_cast<f32>(ay + bmp_h) * inv_ph;
    dirty_rects_.push_back(FontDirtyRect{
        .page_index = page_idx,
        .x = ax,
        .y = ay,
        .width = bmp_w,
        .height = bmp_h,
    });
  }

  auto [it, inserted] = glyph_map_.emplace(key, entry);
  return &it->second;
}

u32 FontAtlas::PageTextureSlot(u32 page_index) const noexcept {
  if (page_index >= pages_.size()) {
    return 0u;
  }
  return pages_[page_index].texture_slot;
}

std::span<const u8> FontAtlas::PagePixels(u32 page_index) const noexcept {
  if (page_index >= pages_.size()) {
    return {};
  }
  return pages_[page_index].pixels;
}

VoidResult FontAtlas::FlushToGpu(rhi::RhiDevice &device, StagingUploader &uploader,
                                 rhi::CommandEncoder &encoder) {
  if (dirty_rects_.empty()) {
    return {};
  }
  if (device_ == nullptr) {
    MOSAIC_TRY(BindDevice(device));
  } else {
    MOSAIC_TRY(EnsureSampler(device));
  }

  std::vector<u8> page_touched(pages_.size(), 0u);
  for (const FontDirtyRect &rect : dirty_rects_) {
    if (rect.page_index >= pages_.size() || rect.width == 0u || rect.height == 0u) {
      continue;
    }
    MOSAIC_TRY(EnsurePageGpu(device, rect.page_index));
    page_touched[rect.page_index] = 1u;
  }

  for (u32 i = 0u; i < pages_.size(); ++i) {
    if (!page_touched[i]) {
      continue;
    }
    Page &page = pages_[i];
    const rhi::ImageLayout old_layout =
        page.gpu_initialized ? rhi::ImageLayout::ShaderReadOnly : rhi::ImageLayout::Undefined;
    const rhi::PipelineStage src_stage =
        page.gpu_initialized ? rhi::PipelineStage::FragmentShader : rhi::PipelineStage::None;
    const rhi::AccessFlags src_access =
        page.gpu_initialized ? rhi::AccessFlags::ShaderRead : rhi::AccessFlags::None;
    rhi::TextureBarrier to_transfer{};
    to_transfer.texture = page.texture;
    to_transfer.before = {src_stage, src_access};
    to_transfer.after = {rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferWrite};
    to_transfer.old_layout = old_layout;
    to_transfer.new_layout = rhi::ImageLayout::TransferDestination;
    MOSAIC_TRY(encoder.Barrier(to_transfer));
  }

  for (const FontDirtyRect &rect : dirty_rects_) {
    if (rect.page_index >= pages_.size() || rect.width == 0u || rect.height == 0u) {
      continue;
    }
    Page &page = pages_[rect.page_index];
    const size_t rect_bytes = static_cast<size_t>(rect.width) * rect.height;
    upload_scratch_.resize(rect_bytes);
    for (u32 row = 0u; row < rect.height; ++row) {
      std::memcpy(upload_scratch_.data() + static_cast<size_t>(row) * rect.width,
                  page.pixels.data() + static_cast<size_t>(rect.y + row) * config_.page_width +
                      rect.x,
                  rect.width);
    }
    MOSAIC_TRY(uploader.StageTextureRegionUpload(encoder, page.texture, rect.x, rect.y, rect.width,
                                                 rect.height, 0u, 0u, rect_bytes,
                                                 std::span<const u8>(upload_scratch_)));
  }

  for (u32 i = 0u; i < pages_.size(); ++i) {
    if (!page_touched[i]) {
      continue;
    }
    Page &page = pages_[i];
    rhi::TextureBarrier to_sampled{};
    to_sampled.texture = page.texture;
    to_sampled.before = {rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferWrite};
    to_sampled.after = {rhi::PipelineStage::FragmentShader, rhi::AccessFlags::ShaderRead};
    to_sampled.old_layout = rhi::ImageLayout::TransferDestination;
    to_sampled.new_layout = rhi::ImageLayout::ShaderReadOnly;
    MOSAIC_TRY(encoder.Barrier(to_sampled));
    page.gpu_initialized = true;
  }

  dirty_rects_.clear();
  return {};
}

bool FontAtlas::AddFlushPass(FrameBuilder &frame, StagingUploader &uploader,
                             std::string_view pass_name, std::string_view after_pass) {
  if (frame.IsSkipped() || dirty_rects_.empty()) {
    return false;
  }
  PassBuilder pass = frame.AddPass(pass_name, rhi::QueueType::Graphics);
  if (!after_pass.empty()) {
    pass.After(after_pass);
  }
  pass.SideEffect(true).Execute([this, &uploader](RenderPassCtx &ctx) -> VoidResult {
    return FlushToGpu(ctx.device, uploader, ctx.encoder);
  });
  return true;
}

void FontAtlas::Release(rhi::RhiDevice &device) noexcept {
  for (Page &page : pages_) {
    if (page.texture) {
      (void)device.Destroy(page.texture);
      page.texture = {};
      page.texture_slot = 0u;
      page.gpu_initialized = false;
    }
  }
  if (sampler_) {
    (void)device.Destroy(sampler_);
    sampler_ = {};
    sampler_slot_ = 0u;
  }
  device_ = nullptr;
}

void FontAtlas::Shutdown(rhi::RhiDevice &device) noexcept {
  Release(device);
  pages_.clear();
  glyph_map_.clear();
  dirty_rects_.clear();
  upload_scratch_.clear();
}

void FontAtlas::Shutdown() noexcept {
  if (device_ != nullptr) {
    Release(*device_);
  }
  pages_.clear();
  glyph_map_.clear();
  dirty_rects_.clear();
  upload_scratch_.clear();
}

} /* namespace mosaic::gfx */
