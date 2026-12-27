#include "modules/editor_assets/picture.hpp"

#include <utility>

namespace mosaic::editor {

namespace {

using assets::TextureFormat;

[[nodiscard]] rhi::Format Sampled(TextureFormat format) noexcept {
  switch (format) {
  case TextureFormat::Rgba8Unorm:
  case TextureFormat::Rgba8Srgb:
    return rhi::Format::R8G8B8A8_UNORM;
  case TextureFormat::Bgra8Unorm:
  case TextureFormat::Bgra8Srgb:
    return rhi::Format::B8G8R8A8_UNORM;
  case TextureFormat::Bc1Unorm:
  case TextureFormat::Bc1Srgb:
    return rhi::Format::BC1_UNORM;
  case TextureFormat::Bc3Unorm:
  case TextureFormat::Bc3Srgb:
    return rhi::Format::BC3_UNORM;
  case TextureFormat::Bc4Unorm:
    return rhi::Format::BC4_UNORM;
  case TextureFormat::Bc5Unorm:
    return rhi::Format::BC5_UNORM;
  case TextureFormat::Bc7Unorm:
  case TextureFormat::Bc7Srgb:
    return rhi::Format::BC7_UNORM;
  case TextureFormat::Unknown:
    break;
  }
  return rhi::Format::UNKNOWN;
}

} // namespace

Result<Picture> LoadPicture(const Assets &assets, std::string_view path) {
  MOSAIC_TRY_ASSIGN(const std::vector<u8> bytes, assets.ReadBytes(path));
  MOSAIC_TRY_ASSIGN(assets::DecodedTexture decoded, assets::DecodeTextureFromMemory(bytes));
  if (decoded.layers != 1u || decoded.faces != 1u || decoded.mips.empty()) {
    return std::unexpected(
        Error{ErrorCategory::UnsupportedFormat, "only two-dimensional textures can be shown"});
  }
  Picture picture{
      .format = Sampled(decoded.format), .mips = std::move(decoded.mips), .stored = decoded.format};
  picture.file_mips = static_cast<u32>(picture.mips.size());
  if (picture.file_mips == 1u && !assets::IsBlockCompressedFormat(picture.stored)) {
    const bool srgb =
        picture.stored == TextureFormat::Rgba8Srgb || picture.stored == TextureFormat::Bgra8Srgb;
    assets::TextureMipLevel &base = picture.mips.front();
    std::vector<assets::MipLevel> chain = assets::GenerateMipChainRgba8(
        {.width = base.width, .height = base.height, .pixels = std::move(base.data)}, srgb);
    picture.mips.clear();
    for (assets::MipLevel &level : chain) {
      picture.mips.push_back(
          {.width = level.width, .height = level.height, .data = std::move(level.pixels)});
    }
  }
  return picture;
}

void Shrink(Picture &picture, u32 side) {
  size_t first = 0u;
  while (first + 1u < picture.mips.size() &&
         (picture.mips[first].width > side || picture.mips[first].height > side)) {
    ++first;
  }
  picture.mips.erase(picture.mips.begin(),
                     picture.mips.begin() + static_cast<std::ptrdiff_t>(first));
}

Result<std::unique_ptr<TextureUploads>> TextureUploads::Create(rhi::RhiDevice &device) {
  MOSAIC_TRY_ASSIGN(gfx::StagingUploader uploader, gfx::StagingUploader::Create(device));
  return std::unique_ptr<TextureUploads>(new TextureUploads(device, std::move(uploader)));
}

Result<rhi::BoundTexture> TextureUploads::Add(rhi::Format format,
                                              std::span<const assets::TextureMipLevel> mips) {
  if (mips.empty() || format == rhi::Format::UNKNOWN) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument, "nothing to upload"});
  }
  if (!encoder_) {
    MOSAIC_TRY_ASSIGN(rhi::CommandEncoder encoder, device_.BeginCommands(rhi::QueueType::Graphics));
    encoder_.emplace(std::move(encoder));
  }
  const u32 count = static_cast<u32>(mips.size());
  MOSAIC_TRY_ASSIGN(const rhi::BoundTexture texture,
                    device_.CreateBoundTexture({.format = format,
                                                .width = mips.front().width,
                                                .height = mips.front().height,
                                                .mip_levels = count,
                                                .usage = rhi::TextureUsage::Sampled |
                                                         rhi::TextureUsage::TransferDestination,
                                                .debug_name = "AssetPicture"}));
  const auto record = [&]() -> VoidResult {
    MOSAIC_TRY(encoder_->Barrier(rhi::TextureBarrier{
        .texture = texture.handle,
        .before = {rhi::PipelineStage::None, rhi::AccessFlags::None},
        .after = {rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferWrite},
        .old_layout = rhi::ImageLayout::Undefined,
        .new_layout = rhi::ImageLayout::TransferDestination,
        .range = {.mip_count = count}}));
    for (u32 i = 0u; i < count; ++i) {
      MOSAIC_TRY(uploader_.StageTextureUpload(*encoder_, texture.handle, mips[i].width,
                                              mips[i].height, i, 0u, mips[i].data.size(),
                                              mips[i].data));
    }
    return encoder_->Barrier(rhi::TextureBarrier{
        .texture = texture.handle,
        .before = {rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferWrite},
        .after = {rhi::PipelineStage::FragmentShader, rhi::AccessFlags::ShaderRead},
        .old_layout = rhi::ImageLayout::TransferDestination,
        .new_layout = rhi::ImageLayout::ShaderReadOnly,
        .range = {.mip_count = count}});
  };
  if (const VoidResult recorded = record(); !recorded) {
    (void)device_.Destroy(texture.handle);
    return std::unexpected(recorded.error());
  }
  return texture;
}

VoidResult TextureUploads::Flush() {
  uploader_.Reclaim(device_);
  if (!encoder_) {
    return {};
  }
  rhi::CommandEncoder encoder = std::move(*encoder_);
  encoder_.reset();
  MOSAIC_TRY_ASSIGN([[maybe_unused]] const rhi::TimelinePoint submitted,
                    uploader_.Submit(device_, std::move(encoder)));
  return {};
}

} // namespace mosaic::editor
