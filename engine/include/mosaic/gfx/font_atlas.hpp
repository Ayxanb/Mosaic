#pragma once

#include <cstddef>
#include <span>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/base/export.hpp>
#include <mosaic/gfx/render_context.hpp>
#include <mosaic/gfx/rhi_pass_utils.hpp>
#include <mosaic/rhi/rhi_device.hpp>

namespace mosaic::gfx {

class StagingUploader;

/// Rasterization mode for FontAtlas glyphs.
enum class FontRenderMode : u8 {
  Bitmap = 0u,
  Sdf = 1u,
};

/// Creation configuration for a paged R8_UNORM Unicode FontAtlas.
struct FontAtlasConfig {
  u32 page_width = 1024u;
  u32 page_height = 1024u;
  u32 max_pages = 8u;
  u32 glyph_padding = 2u;
  FontRenderMode mode = FontRenderMode::Bitmap;
  /// SDF padding in texels around each glyph when mode == FontRenderMode::Sdf.
  u32 sdf_padding = 4u;
  u8 sdf_onedge_value = 128u;
  f32 sdf_pixel_dist_scale = 32.0f;
};

/// Key identifying a cached rasterized glyph at a quantized physical pixel height.
struct GlyphKey {
  u32 codepoint = 0u;
  /// Quantized physical pixel height (round(pixel_size * dpi_scale * 4)).
  u32 pixel_size_q = 0u;

  constexpr bool operator==(const GlyphKey &) const noexcept = default;
};

struct GlyphKeyHash {
  [[nodiscard]] size_t operator()(const GlyphKey &k) const noexcept {
    const u64 combined = (static_cast<u64>(k.codepoint) << 32u) | static_cast<u64>(k.pixel_size_q);
    return static_cast<size_t>(combined ^ (combined >> 33u));
  }
};

/// Metrics and atlas UV coordinates of one cached glyph.
struct GlyphEntry {
  u32 page_index = 0u;
  u32 atlas_x = 0u;
  u32 atlas_y = 0u;
  u32 width = 0u;
  u32 height = 0u;
  f32 u0 = 0.0f;
  f32 v0 = 0.0f;
  f32 u1 = 0.0f;
  f32 v1 = 0.0f;
  /// Bearing offset in logical pixels relative to the pen baseline.
  f32 bearing_x = 0.0f;
  f32 bearing_y = 0.0f;
  /// Logical pixel horizontal advance.
  f32 advance = 0.0f;
  /// Logical quad width and height (physical bitmap size divided by dpi_scale).
  f32 logical_width = 0.0f;
  f32 logical_height = 0.0f;
  bool has_bitmap = false;
  bool is_sdf = false;
};

/// Pending dirty sub-rectangle queued for GPU upload on a specific atlas page.
struct FontDirtyRect {
  u32 page_index = 0u;
  u32 x = 0u;
  u32 y = 0u;
  u32 width = 0u;
  u32 height = 0u;
};

/// Vertical font metrics at a logical pixel size.
struct FontMetrics {
  f32 ascent = 0.0f;
  f32 descent = 0.0f;
  f32 line_gap = 0.0f;
  f32 line_height = 0.0f;
};

/// Append-only paged R8_UNORM Unicode font atlas supporting HiDPI multi-scale bitmap
/// rasterization, opt-in SDF generation, dirty sub-rect GPU flushing, and a built-in fallback font
/// when no TTF is supplied. Move-only. The bound RhiDevice must outlive the atlas.
class MOSAIC_GFX_API FontAtlas {
public:
  FontAtlas() = default;
  FontAtlas(const FontAtlas &) = delete;
  FontAtlas &operator=(const FontAtlas &) = delete;
  FontAtlas(FontAtlas &&other) noexcept;
  FontAtlas &operator=(FontAtlas &&other) noexcept;
  ~FontAtlas() noexcept;

  /// Creates a TrueType-backed Unicode atlas. Copies ttf_bytes for on-demand rasterization.
  [[nodiscard]] static Result<FontAtlas> CreateFromTtfMemory(std::span<const u8> ttf_bytes,
                                                             const FontAtlasConfig &cfg = {});

  /// Creates a fallback atlas using an embedded 5x7 glyph rasterizer (works without a TTF file).
  [[nodiscard]] static FontAtlas CreateBuiltinFallback(const FontAtlasConfig &cfg = {});

  /// Binds an RhiDevice so newly allocated pages immediately receive R8_UNORM GPU textures and
  /// bindless slots before HudRenderer queues draws. Optional: FlushToGpu also binds if unset.
  [[nodiscard]] VoidResult BindDevice(rhi::RhiDevice &device);

  [[nodiscard]] FontMetrics Metrics(f32 pixel_size, f32 dpi_scale = 1.0f) const noexcept;
  [[nodiscard]] f32 Kerning(u32 cp_left, u32 cp_right, f32 pixel_size,
                            f32 dpi_scale = 1.0f) const noexcept;

  /// Resolves or lazily rasterizes a Unicode codepoint at pixel_size * dpi_scale.
  /// Returns nullptr only if the atlas has no available page space.
  [[nodiscard]] const GlyphEntry *ResolveGlyph(u32 codepoint, f32 pixel_size,
                                               f32 dpi_scale = 1.0f);

  [[nodiscard]] bool HasDirtyRects() const noexcept { return !dirty_rects_.empty(); }
  [[nodiscard]] u32 DirtyRectCount() const noexcept {
    return static_cast<u32>(dirty_rects_.size());
  }
  [[nodiscard]] u32 PageCount() const noexcept { return static_cast<u32>(pages_.size()); }
  [[nodiscard]] u32 CachedGlyphCount() const noexcept {
    return static_cast<u32>(glyph_map_.size());
  }
  [[nodiscard]] const FontAtlasConfig &Config() const noexcept { return config_; }
  [[nodiscard]] bool IsSdf() const noexcept { return config_.mode == FontRenderMode::Sdf; }

  [[nodiscard]] u32 PageTextureSlot(u32 page_index) const noexcept;
  [[nodiscard]] u32 SamplerSlot() const noexcept { return sampler_slot_; }
  [[nodiscard]] std::span<const u8> PagePixels(u32 page_index) const noexcept;

  /// Uploads all pending dirty sub-rectangles to their R8_UNORM GPU page textures and transitions
  /// them to ShaderReadOnly. No-op when HasDirtyRects() is false.
  [[nodiscard]] VoidResult FlushToGpu(rhi::RhiDevice &device, StagingUploader &uploader,
                                      rhi::CommandEncoder &encoder);

  /// Schedules a FrameGraph pre-pass ("FontAtlasFlush") when dirty rects are pending.
  /// Returns true if a pass was added, false when clean or skipped.
  [[nodiscard]] bool AddFlushPass(FrameBuilder &frame, StagingUploader &uploader,
                                  std::string_view pass_name = "FontAtlasFlush",
                                  std::string_view after_pass = {});

  void Shutdown(rhi::RhiDevice &device) noexcept;
  void Shutdown() noexcept;

private:
  struct Page {
    std::vector<u8> pixels{};
    u32 cursor_x = 0u;
    u32 cursor_y = 0u;
    u32 shelf_height = 0u;
    rhi::TextureHandle texture{};
    u32 texture_slot = 0u;
    bool gpu_initialized = false;
  };

  struct TtfFontState;

  [[nodiscard]] VoidResult EnsureSampler(rhi::RhiDevice &device);
  [[nodiscard]] VoidResult EnsurePageGpu(rhi::RhiDevice &device, u32 page_index);
  [[nodiscard]] bool AllocateRect(u32 w, u32 h, u32 &out_page, u32 &out_x, u32 &out_y);
  void Release(rhi::RhiDevice &device) noexcept;

  FontAtlasConfig config_{};
  std::vector<u8> ttf_storage_{};
  std::vector<u8> ttf_info_blob_{};
  bool has_ttf_ = false;
  i32 ttf_ascent_ = 0;
  i32 ttf_descent_ = 0;
  i32 ttf_line_gap_ = 0;

  rhi::RhiDevice *device_ = nullptr;
  rhi::SamplerHandle sampler_{};
  u32 sampler_slot_ = 0u;

  std::vector<Page> pages_{};
  std::unordered_map<GlyphKey, GlyphEntry, GlyphKeyHash> glyph_map_{};
  std::vector<FontDirtyRect> dirty_rects_{};
  std::vector<u8> upload_scratch_{};
};

} // namespace mosaic::gfx
