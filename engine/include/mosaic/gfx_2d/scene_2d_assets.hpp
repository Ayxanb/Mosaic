#pragma once

#include <memory>
#include <string_view>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/base/export.hpp>
#include <mosaic/gfx/font_atlas.hpp>
#include <mosaic/gfx/render_context.hpp>
#include <mosaic/gfx_2d/renderer_2d.hpp>
#include <mosaic/rhi/rhi_device.hpp>

namespace mosaic {
class Assets;
} // namespace mosaic

namespace mosaic::gfx_2d {

/// Loads the textures and TrueType fonts that 2D and UI components name by virtual path. Give it to
/// Renderer2DInput::assets: what a drawn component names starts loading then, on
/// mosaic::jobsystem background jobs, and is drawn once it is there. Until then a widget is drawn
/// in its plain color and its text in the font of the scene. Main thread only.
class MOSAIC_GFX_2D_API Scene2DAssets {
public:
  /// Both must outlive the object. `assets` is read from worker threads.
  [[nodiscard]] static Result<Scene2DAssets> Create(rhi::RhiDevice &device, const Assets &assets);

  Scene2DAssets(Scene2DAssets &&) noexcept;
  Scene2DAssets &operator=(Scene2DAssets &&) noexcept;
  ~Scene2DAssets();

  /// Uploads what has been loaded. Call it once a frame, outside BeginFrame and EndFrame. A file
  /// that does not load is logged once and is no error here, see LoadError.
  [[nodiscard]] VoidResult Update();

  /// The texture at a virtual path; slot 0 until it has been loaded, which the first call starts.
  [[nodiscard]] Texture2DRef Texture(std::string_view path);
  /// The same for a font; null until it has been loaded.
  [[nodiscard]] gfx::FontAtlas *Font(std::string_view path);
  /// Of a linear sampler that clamps.
  [[nodiscard]] u32 SamplerSlot() const noexcept;

  /// Files being read or waiting for their upload.
  [[nodiscard]] u32 PendingCount() const noexcept;
  /// Why the file at a virtual path did not load, or null. Valid until the next call that is not
  /// const.
  [[nodiscard]] const Error *LoadError(std::string_view path) const;
  /// Reads a changed file again if it is in use. If the new version does not load, the previous one
  /// stays.
  void Reload(std::string_view path);
  /// Cancels what is loading, waits for reads under way and releases everything. Call it before
  /// `assets` is mounted anew.
  void Clear();

private:
  friend class Renderer2DPass;
  /// Copies the glyphs drawn for the first time in this frame to the GPU.
  [[nodiscard]] VoidResult FlushFonts(rhi::CommandEncoder &encoder);
  void Track(gfx::FrameBuilder &frame);

  struct Impl;
  explicit Scene2DAssets(std::unique_ptr<Impl> impl) noexcept;
  std::unique_ptr<Impl> impl_;
};

} // namespace mosaic::gfx_2d
