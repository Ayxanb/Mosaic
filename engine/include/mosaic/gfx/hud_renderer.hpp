#pragma once

#include <array>
#include <cstddef>
#include <span>
#include <string_view>
#include <vector>

namespace mosaic {
class Assets;
} // namespace mosaic

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/gfx/font_atlas.hpp>
#include <mosaic/gfx/render_context.hpp>
#include <mosaic/gfx/rhi_pass_utils.hpp>
#include <mosaic/gfx/text_layout.hpp>
#include <mosaic/math/math.hpp>
#include <mosaic/rhi/rhi_device.hpp>

namespace mosaic::gfx_2d {
class Renderer2DPass;
} // namespace mosaic::gfx_2d

namespace mosaic::gfx {

class StagingUploader;

/// Tightly packed quad vertex: position in pixels, UV, RGBA8 color.
struct HudVertex {
  f32 px = 0.0f;
  f32 py = 0.0f;
  f32 u = 0.0f;
  f32 v = 0.0f;
  u32 rgba = 0xFFFFFFFFu;
};
static_assert(sizeof(HudVertex) == 20);

/// Clip rectangle of a batch, in pixels.
struct HudScissorRect {
  i32 x = 0;
  i32 y = 0;
  u32 width = 0u;
  u32 height = 0u;
  bool enabled = false;

  constexpr bool operator==(const HudScissorRect &) const noexcept = default;
};

enum class HudBlend : u8 {
  Alpha,
  /// Source color scaled by alpha is added to the target.
  Additive,
};

/// Fragment sampling mode for UI quads (matches ui_quad.slang flags bits 0..1).
enum class HudDrawMode : u8 {
  Rgba = 0u,
  AlphaMaskR8 = 1u,
  SdfR8 = 2u,
};

/// Contiguous vertex range sharing texture/sampler slots, scissor, blend, and sampling mode.
struct HudDrawBatch {
  u32 first_vertex = 0u;
  u32 vertex_count = 0u;
  u32 texture_slot = 0u;
  u32 sampler_slot = 0u;
  HudScissorRect scissor{};
  HudBlend blend = HudBlend::Alpha;
  HudDrawMode mode = HudDrawMode::Rgba;
  f32 sdf_px_range = 0.0f;
  f32 sdf_edge = 0.5f;
};

/// A baked ASCII glyph: rectangle in atlas texels, normalized atlas UVs, offset from the pen on the
/// baseline and pen advance in pixels.
struct HudGlyphMetrics {
  f32 x0 = 0.0f;
  f32 y0 = 0.0f;
  f32 x1 = 0.0f;
  f32 y1 = 0.0f;
  f32 u0 = 0.0f;
  f32 v0 = 0.0f;
  f32 u1 = 0.0f;
  f32 v1 = 0.0f;
  f32 xoff = 0.0f;
  f32 yoff = 0.0f;
  f32 xadvance = 0.0f;
};

/// A baked TrueType ASCII (32..126) font: CPU RGBA8 pixels (white, coverage in alpha) and, after
/// Upload, a GPU texture. Move-only; an uploaded atlas must be shut down or destroyed before its
/// device.
struct MOSAIC_GFX_API HudFontAtlas {
  static constexpr u8 kFirstChar = 32u;
  static constexpr u8 kLastChar = 126u;
  static constexpr size_t kGlyphCount = static_cast<size_t>(kLastChar - kFirstChar + 1u);

  HudFontAtlas() = default;
  HudFontAtlas(const HudFontAtlas &) = delete;
  HudFontAtlas &operator=(const HudFontAtlas &) = delete;
  HudFontAtlas(HudFontAtlas &&other) noexcept;
  HudFontAtlas &operator=(HudFontAtlas &&other) noexcept;
  ~HudFontAtlas() noexcept;

  std::array<HudGlyphMetrics, kGlyphCount> glyphs{};
  std::vector<u8> pixels_rgba8{};
  u32 atlas_w = 0u;
  u32 atlas_h = 0u;
  f32 pixel_height = 0.0f;
  f32 ascent = 0.0f;
  f32 line_height = 0.0f;
  rhi::TextureHandle texture{};
  u32 texture_slot = 0u;
  u32 sampler_slot = 0u;
  rhi::RhiDevice *device = nullptr;

  /// CPU only; ttf_bytes is not retained. pixel_height is the font height in pixels and the atlas
  /// sides are at most 8192. Fails with ParseFailure for a bad font, InvalidArgument for bad sizes
  /// or glyphs that do not fit.
  [[nodiscard]] static Result<HudFontAtlas> BakeFromTtfMemory(std::span<const u8> ttf_bytes,
                                                              f32 pixel_height, u32 atlas_w = 512u,
                                                              u32 atlas_h = 512u);

  [[nodiscard]] bool IsUploaded() const noexcept {
    return static_cast<bool>(texture) && texture_slot != 0u && sampler_slot != 0u;
  }

  /// Records the atlas upload on encoder through uploader, so several fonts share one submission
  /// without stalling. The atlas is drawable by work submitted after that encoder. Replaces an
  /// earlier upload. The sampler is not owned and must outlive the atlas.
  [[nodiscard]] VoidResult Upload(rhi::RhiDevice &device, StagingUploader &uploader,
                                  rhi::CommandEncoder &encoder, rhi::SamplerHandle sampler);
  void Shutdown(rhi::RhiDevice &device) noexcept;
  void Shutdown() noexcept;
};

/// The format pre-builds the pipeline; AddToGraph rebuilds it when its target differs.
struct HudDesc {
  rhi::Format output_format = rhi::Format::B8G8R8A8_UNORM_SRGB;
  /// For a target that holds sRGB-encoded color in a format that does not encode by itself. What is
  /// translucent is then blended in that encoding.
  bool encode_srgb = false;
};

/// Per-frame inputs of HudRenderer.
struct HudInput {
  GraphHandle target{};
  std::string_view pass_name = "HudOverlay";
  std::string_view after_pass{};
  /// Optional Unicode FontAtlas + StagingUploader: when attached and dirty, AddToGraph schedules
  /// font_flush_pass_name before pass_name automatically.
  FontAtlas *font_atlas = nullptr;
  StagingUploader *font_uploader = nullptr;
  std::string_view font_flush_pass_name = "FontAtlasFlush";
};

/// Immediate-mode 2D batcher with solid and textured quads, 9-slice panels, nested scissoring,
/// outlines, crosshairs, baked TTF text and a built-in 5x7 bitmap font. Coordinates are target
/// pixels with the origin top-left, colors linear RGBA in [0, 1]. Quads draw in submission order
/// and stay queued until Clear. The device must outlive a created renderer.
class MOSAIC_GFX_API HudRenderer {
public:
  static constexpr u32 kFramesInFlight = 3u;

  HudRenderer() = default;
  HudRenderer(const HudRenderer &) = delete;
  HudRenderer &operator=(const HudRenderer &) = delete;
  HudRenderer(HudRenderer &&other) noexcept;
  HudRenderer &operator=(HudRenderer &&other) noexcept;
  ~HudRenderer() noexcept;

  /// A default-constructed batcher collects quads but cannot draw them.
  [[nodiscard]] static Result<HudRenderer> Create(rhi::RhiDevice &device, const Assets &assets,
                                                  const HudDesc &desc = {});
  void Destroy() noexcept;
  [[nodiscard]] bool IsValid() const noexcept { return static_cast<bool>(ui_vs_); }

  /// Drops queued quads and scissors and restores Alpha blending; call once per frame.
  void Clear();

  /// Blend mode of the quads queued from now on.
  void SetBlend(HudBlend blend) noexcept { blend_ = blend; }

  /// Solid rectangle; an empty size draws nothing.
  void DrawRect(f32 x, f32 y, f32 w, f32 h, const glm::vec4 &color);
  /// Arbitrary quad; corners run top-left, top-right, bottom-right, bottom-left. Texture slot 0
  /// draws a solid color.
  void DrawQuad(const std::array<glm::vec2, 4> &corners, const glm::vec4 &color,
                u32 texture_bindless = 0u, u32 sampler_bindless = 0u,
                const glm::vec2 &uv_min = glm::vec2{0.0f, 0.0f},
                const glm::vec2 &uv_max = glm::vec2{1.0f, 1.0f});
  void DrawTexturedRect(f32 x, f32 y, f32 w, f32 h, u32 texture_bindless, u32 sampler_bindless,
                        const glm::vec4 &tint = glm::vec4{1.0f},
                        const glm::vec2 &uv_min = glm::vec2{0.0f, 0.0f},
                        const glm::vec2 &uv_max = glm::vec2{1.0f, 1.0f});
  /// Borders are in texels of a tex_w x tex_h texture and keep that size in pixels, shrinking when
  /// the rectangle is too small for them.
  void DrawNineSlice(f32 x, f32 y, f32 w, f32 h, f32 border_left, f32 border_top, f32 border_right,
                     f32 border_bottom, u32 texture_bindless, u32 sampler_bindless, f32 tex_w,
                     f32 tex_h, const glm::vec4 &tint = glm::vec4{1.0f});
  /// The outline grows inward from the rectangle.
  void DrawRectOutline(f32 x, f32 y, f32 w, f32 h, f32 thickness, const glm::vec4 &color);
  /// Four arms of length size, starting gap pixels from the center.
  void DrawCrosshair(f32 center_x, f32 center_y, f32 size, f32 gap, f32 thickness,
                     const glm::vec4 &color);
  /// Built-in bitmap font with (x, y) at the top left. scale is pixels per font pixel; a character
  /// advances 6 and a line 8 font pixels. Bytes outside ASCII draw as '?'.
  void DrawText(f32 x, f32 y, f32 scale, std::string_view text, const glm::vec4 &color);
  /// (x, y) is the top left of the first line and scale multiplies the atlas pixel_height. Draws
  /// nothing until the atlas is uploaded.
  void DrawTextTtf(const HudFontAtlas &font, f32 x, f32 y, std::string_view text,
                   const glm::vec4 &color, f32 scale = 1.0f);
  /// Extent DrawTextTtf advances over: widest line by line count.
  [[nodiscard]] static glm::vec2 MeasureTextTtf(const HudFontAtlas &font, std::string_view text,
                                                f32 scale = 1.0f) noexcept;
  /// Draws a precomputed Unicode TextLayout using R8_UNORM alpha-mask or SDF quads.
  void DrawTextLayout(const FontAtlas &atlas, const text::TextLayout &layout, f32 x, f32 y,
                      const glm::vec4 &color, f32 sdf_px_range = 4.0f, f32 sdf_edge = 0.5f);
  /// Shapes and draws UTF-8 text via FontAtlas and mosaic::gfx::text::LayoutText.
  void DrawUnicodeText(FontAtlas &atlas, f32 x, f32 y, std::string_view utf8,
                       const glm::vec4 &color, const text::TextLayoutConfig &cfg = {});

  /// Pushes a clip rectangle intersected with the active one; it applies to quads queued until
  /// PopScissor.
  void PushScissor(i32 x, i32 y, u32 w, u32 h);
  void PopScissor();

  /// True if (mx, my) lies inside [x, x + w) x [y, y + h).
  [[nodiscard]] static bool HitTestRect(f32 mx, f32 my, f32 x, f32 y, f32 w, f32 h) noexcept;

  /// Vertices() and Batches() are invalidated by Clear and the Draw functions.
  [[nodiscard]] std::span<const HudVertex> Vertices() const;
  [[nodiscard]] std::span<const HudDrawBatch> Batches() const noexcept;
  [[nodiscard]] u32 QuadCount() const;

  /// Replaces the vertex or fragment shader and rebuilds the pipelines. On success the renderer
  /// owns new_shader; on failure the old shader stays and new_shader is still the caller's.
  [[nodiscard]] VoidResult ReloadShader(rhi::RhiDevice &device, rhi::ShaderStage stage,
                                        rhi::ShaderHandle new_shader);
  [[nodiscard]] rhi::PipelineHandle Pipeline() const noexcept { return ui_pipeline_; }
  [[nodiscard]] rhi::PipelineHandle AdditivePipeline() const noexcept { return additive_pipeline_; }

  /// Draws the queued quads over target and returns it; adds no pass when nothing is queued. The
  /// quads are read when the graph executes. Returns an invalid handle on a skipped frame, an
  /// invalid renderer or without a target.
  [[nodiscard]] GraphHandle AddToGraph(FrameBuilder &frame, const HudInput &input);

private:
  friend class ::mosaic::gfx_2d::Renderer2DPass;

  [[nodiscard]] VoidResult Init(rhi::RhiDevice &device, const Assets &assets, const HudDesc &desc);
  void Release(rhi::RhiDevice &device) noexcept;
  [[nodiscard]] VoidResult SetOutputFormat(rhi::RhiDevice &device, rhi::Format output_format);
  [[nodiscard]] bool UploadAndDraw(rhi::RhiDevice &device, rhi::CommandEncoder &enc, u32 viewport_w,
                                   u32 viewport_h);
  [[nodiscard]] VoidResult RebuildPipeline(rhi::RhiDevice &device, rhi::Format output_format);
  void EmitQuad(f32 x, f32 y, f32 w, f32 h, const glm::vec2 &uv_min, const glm::vec2 &uv_max,
                const glm::vec4 &color, u32 texture_slot, u32 sampler_slot,
                HudDrawMode mode = HudDrawMode::Rgba, f32 sdf_px_range = 0.0f, f32 sdf_edge = 0.5f);
  void DrawQuadWithMode(const std::array<glm::vec2, 4> &corners, const glm::vec4 &color,
                        u32 texture_bindless, u32 sampler_bindless, const glm::vec2 &uv_min,
                        const glm::vec2 &uv_max, HudDrawMode mode, f32 sdf_px_range, f32 sdf_edge);
  [[nodiscard]] HudScissorRect CurrentScissor() const noexcept;

  rhi::RhiDevice *device_ = nullptr;
  std::vector<HudVertex> vertices_;
  std::vector<HudDrawBatch> batches_;
  std::vector<HudScissorRect> scissor_stack_;
  DynamicVertexRing<kFramesInFlight> vertex_ring_{};
  rhi::ShaderHandle ui_vs_{};
  rhi::ShaderHandle ui_fs_{};
  rhi::PipelineHandle ui_pipeline_{};
  rhi::PipelineHandle additive_pipeline_{};
  HudBlend blend_ = HudBlend::Alpha;
  rhi::Format output_format_ = rhi::Format::UNKNOWN;
  bool encode_srgb_ = false;
};

} // namespace mosaic::gfx
