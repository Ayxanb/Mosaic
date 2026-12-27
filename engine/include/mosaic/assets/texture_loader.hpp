#pragma once

#include <expected>
#include <span>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>

namespace mosaic::assets {

/// Decoder limits: pixels per side and pixels in total.
inline constexpr u32 kMaxImageDimension = 16384;
inline constexpr u64 kMaxImagePixels = 32ull * 1024 * 1024;
/// Tightly packed RGBA8, rows top to bottom unless flipped on decode.
struct DecodedImage {
  u32 width = 0;
  u32 height = 0;
  u32 channels = 4;
  std::vector<u8> pixels;
};

/// One level of an RGBA8 mip chain.
struct MipLevel {
  u32 width = 0;
  u32 height = 0;
  std::vector<u8> pixels;
};

enum class TextureFormat : u8 {
  Unknown = 0u,
  Rgba8Unorm = 1u,
  Rgba8Srgb = 2u,
  Bc4Unorm = 3u,
  Bc5Unorm = 4u,
  Bc7Unorm = 5u,
  Bc7Srgb = 6u,
  Bc1Unorm = 7u,
  Bc1Srgb = 8u,
  Bc3Unorm = 9u,
  Bc3Srgb = 10u,
  Bgra8Unorm = 11u,
  Bgra8Srgb = 12u,
};

/// One mip level. data holds every layer and face of the level.
struct TextureMipLevel {
  u32 width = 0u;
  u32 height = 0u;
  std::vector<u8> data;
};

/// GPU-ready texture with mips ordered largest first. faces is 6 for cubemaps, else 1.
struct DecodedTexture {
  u32 width = 0u;
  u32 height = 0u;
  u32 layers = 1u;
  u32 faces = 1u;
  TextureFormat format = TextureFormat::Unknown;
  std::vector<TextureMipLevel> mips;
};

using DecodedCompressedTexture = DecodedTexture;

/// True for the 4x4 block formats (BC1/3/4/5/7).
[[nodiscard]] MOSAIC_ASSETS_API bool IsBlockCompressedFormat(TextureFormat format) noexcept;

/// Tightly packed bytes of one 2D slice; 0 for an invalid format or size, or on overflow.
[[nodiscard]] MOSAIC_ASSETS_API u64 ComputeTextureMipBytes(u32 width, u32 height,
                                                           TextureFormat format) noexcept;

/// Decodes PNG, JPEG, TGA, BMP, PSD, GIF, HDR or PIC to RGBA8; HDR input is reduced to 8 bits.
/// Fails with InvalidArgument for empty input and ParseFailure for undecodable or oversized images.
[[nodiscard]] MOSAIC_ASSETS_API std::expected<DecodedImage, mosaic::Error>
DecodeImageFromMemory(std::span<const u8> encoded_bytes, bool flip_vertical = false);

/// Decodes a KTX2 container (supercompressionScheme == None) from memory into
/// GPU-ready mip levels supporting VkFormat RGBA8/BGRA8 and BC1/BC3/BC4/BC5/BC7
/// block-compressed formats. The file must be spec-conforming: a basic Data
/// Format Descriptor matching vkFormat, and tightly sized, aligned,
/// non-overlapping levels stored smallest first.
[[nodiscard]] MOSAIC_ASSETS_API std::expected<DecodedTexture, mosaic::Error>
/// Decodes a KTX2 file without supercompression, in RGBA8/BGRA8 or BC1/3/4/5/7. The file must be
/// conforming: a basic Data Format Descriptor matching vkFormat, and tightly sized, aligned,
/// non-overlapping levels stored smallest first.
DecodeKtx2FromMemory(std::span<const u8> ktx2_bytes);

/// Decodes a DDS container (standard 124-byte DDS_HEADER + optional 20-byte
/// DDS_HEADER_DXT10) from memory into GPU-ready mip levels supporting DX9
/// FourCC (DXT1, DXT5, ATI1/BC4U, ATI2/BC5U, DX10), DXGI formats (BC1/BC3/BC4/
/// BC5/BC7, R8G8B8A8, B8G8R8A8), and uncompressed 32-bit RGBA8/BGRA8.
[[nodiscard]] MOSAIC_ASSETS_API Result<DecodedCompressedTexture>
/// Decodes a DDS file (DX9 FourCC, DXT10 header or uncompressed 32-bit). `srgb_hint` picks the sRGB
/// variant where the format has one; volume textures and partial cubemaps are rejected.
DecodeDdsFromMemory(std::span<const u8> dds_bytes, bool srgb_hint = true);

/// Canonical unified texture decoder: auto-dispatches by magic bytes across
/// KTX2, DDS ("DDS "), and standard images
/// (PNG, JPEG, TGA, BMP, PSD, GIF, HDR, PIC).
[[nodiscard]] MOSAIC_ASSETS_API Result<DecodedTexture>
/// Dispatches on magic bytes to KTX2, DDS or the image decoder. `flip_vertical` applies only to
/// plain images and `srgb_hint` not to KTX2, whose format comes from the file. Plain images yield a
/// single mip.
DecodeTextureFromMemory(std::span<const u8> encoded_bytes, bool srgb_hint = true,
                        bool flip_vertical = false);

/// Box-filtered chain from `base` down to 1x1, including level 0. With `srgb`, colour is averaged
/// in linear space and alpha stays linear. Empty if the image is not a complete RGBA8 image.
[[nodiscard]] MOSAIC_ASSETS_API std::vector<MipLevel>
GenerateMipChainRgba8(const DecodedImage &base, bool srgb = true);

} // namespace mosaic::assets
