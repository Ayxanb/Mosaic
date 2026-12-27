#pragma once

#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include <mosaic/assets/assets.hpp>
#include <mosaic/assets/texture_loader.hpp>
#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/gfx/staging_uploader.hpp>
#include <mosaic/rhi/rhi_device.hpp>

namespace mosaic::editor {

/// The texels of a texture file, ready to upload.
struct Picture {
  /// Never an sRGB format: the UI blends the stored values as they are, so nothing may decode them.
  rhi::Format format = rhi::Format::UNKNOWN;
  std::vector<assets::TextureMipLevel> mips{};                   ///< Largest first.
  assets::TextureFormat stored = assets::TextureFormat::Unknown; ///< The format of the file.
  u32 file_mips = 0u; ///< Levels the file holds; further ones of `mips` were made from them.
};

/// Reads and decodes a texture. An image with a single level gets a chain down to 1x1, so that it
/// also shrinks well. Runs on any thread.
[[nodiscard]] Result<Picture> LoadPicture(const Assets &assets, std::string_view path);

/// Drops the levels that are wider or higher than `side`, but never the last one.
void Shrink(Picture &picture, u32 side);

/// New textures, recorded into one command buffer and submitted together, outside the frame graph.
/// Main thread only.
class TextureUploads {
public:
  /// `device` must outlive the object.
  [[nodiscard]] static Result<std::unique_ptr<TextureUploads>> Create(rhi::RhiDevice &device);

  [[nodiscard]] rhi::RhiDevice &Device() const noexcept { return device_; }
  /// A sampled texture with these levels, readable by work submitted after the next Flush. The
  /// caller destroys it.
  [[nodiscard]] Result<rhi::BoundTexture> Add(rhi::Format format,
                                              std::span<const assets::TextureMipLevel> mips);
  [[nodiscard]] VoidResult Flush();

private:
  TextureUploads(rhi::RhiDevice &device, gfx::StagingUploader uploader) noexcept
      : device_(device), uploader_(std::move(uploader)) {}

  rhi::RhiDevice &device_;
  gfx::StagingUploader uploader_;
  std::optional<rhi::CommandEncoder> encoder_{};
};

} // namespace mosaic::editor
