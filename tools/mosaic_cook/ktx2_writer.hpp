#pragma once

#include <span>
#include <vector>

#include <mosaic/assets/texture_loader.hpp>
#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>

namespace mosaic::cook {

/* Block-compressed formats the cooker emits; the values are the VkFormat numbers. */
enum class Ktx2Format : u32 {
  Bc4Unorm = 139u,
  Bc5Unorm = 141u,
  Bc7Unorm = 145u,
  Bc7Srgb = 146u,
};

/* Serializes a 2D KTX2 file without supercompression: basic Data Format Descriptor, KTXwriter
 * key, then the levels from smallest to largest. levels[0] is the base level and every level must
 * hold exactly the blocks its extent needs. */
[[nodiscard]] Result<std::vector<u8>> EncodeKtx2(Ktx2Format format, u32 width, u32 height,
                                                 std::span<const std::vector<u8>> levels);

struct CookedTexture {
  std::vector<u8> ktx2;
  u32 mip_count = 0u;
  u64 payload_bytes = 0u;
};

/* Compresses an RGBA8 image, optionally with a full mip chain. Mips of an sRGB format are filtered
 * in linear space (alpha is always linear). */
[[nodiscard]] Result<CookedTexture> CookKtx2(const assets::DecodedImage &image, Ktx2Format format,
                                             bool mipmaps);

} /* namespace mosaic::cook */
