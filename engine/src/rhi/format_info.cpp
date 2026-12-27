#include "format_info.hpp"

namespace mosaic::rhi::detail {
bool IsCompressedFormat(Format f) {
  switch (f) {
  case Format::BC1_UNORM:
  case Format::BC1_UNORM_SRGB:
  case Format::BC2_UNORM:
  case Format::BC2_UNORM_SRGB:
  case Format::BC3_UNORM:
  case Format::BC3_UNORM_SRGB:
  case Format::BC4_UNORM:
  case Format::BC4_SNORM:
  case Format::BC5_UNORM:
  case Format::BC5_SNORM:
  case Format::BC6H_UF16:
  case Format::BC6H_SF16:
  case Format::BC7_UNORM:
  case Format::BC7_UNORM_SRGB:
  case Format::ETC2_R8G8B8_UNORM:
  case Format::ETC2_R8G8B8_UNORM_SRGB:
  case Format::ETC2_R8G8B8A1_UNORM:
  case Format::ETC2_R8G8B8A1_UNORM_SRGB:
  case Format::ETC2_R8G8B8A8_UNORM:
  case Format::ETC2_R8G8B8A8_UNORM_SRGB:
  case Format::EAC_R11_UNORM:
  case Format::EAC_R11_SNORM:
  case Format::EAC_RG11_UNORM:
  case Format::EAC_RG11_SNORM:
  case Format::ASTC_4x4_UNORM:
  case Format::ASTC_4x4_UNORM_SRGB:
  case Format::ASTC_6x6_UNORM:
  case Format::ASTC_6x6_UNORM_SRGB:
  case Format::ASTC_8x8_UNORM:
  case Format::ASTC_8x8_UNORM_SRGB:
    return true;
  default:
    return false;
  }
}

u32 FormatBlockBytes(Format f) {
  switch (f) {
  case Format::BC1_UNORM:
  case Format::BC1_UNORM_SRGB:
  case Format::BC4_UNORM:
  case Format::BC4_SNORM:
  case Format::ETC2_R8G8B8_UNORM:
  case Format::ETC2_R8G8B8_UNORM_SRGB:
  case Format::ETC2_R8G8B8A1_UNORM:
  case Format::ETC2_R8G8B8A1_UNORM_SRGB:
  case Format::EAC_R11_UNORM:
  case Format::EAC_R11_SNORM:
    return 8;
  case Format::BC2_UNORM:
  case Format::BC2_UNORM_SRGB:
  case Format::BC3_UNORM:
  case Format::BC3_UNORM_SRGB:
  case Format::BC5_UNORM:
  case Format::BC5_SNORM:
  case Format::BC6H_UF16:
  case Format::BC6H_SF16:
  case Format::BC7_UNORM:
  case Format::BC7_UNORM_SRGB:
  case Format::ETC2_R8G8B8A8_UNORM:
  case Format::ETC2_R8G8B8A8_UNORM_SRGB:
  case Format::EAC_RG11_UNORM:
  case Format::EAC_RG11_SNORM:
  case Format::ASTC_4x4_UNORM:
  case Format::ASTC_4x4_UNORM_SRGB:
  case Format::ASTC_6x6_UNORM:
  case Format::ASTC_6x6_UNORM_SRGB:
  case Format::ASTC_8x8_UNORM:
  case Format::ASTC_8x8_UNORM_SRGB:
    return 16;
  default:
    return 0;
  }
}

void FormatBlockFootprint(Format f, u32 &outW, u32 &outH) {
  switch (f) {
  case Format::ASTC_6x6_UNORM:
  case Format::ASTC_6x6_UNORM_SRGB:
    outW = 6;
    outH = 6;
    return;
  case Format::ASTC_8x8_UNORM:
  case Format::ASTC_8x8_UNORM_SRGB:
    outW = 8;
    outH = 8;
    return;
  default:
    /* All BC + ETC2 + EAC + ASTC_4x4 use a 4x4 footprint. */
    outW = 4;
    outH = 4;
    return;
  }
}

u64 FormatMipSizeBytes(Format f, u32 mipWidth, u32 mipHeight) {
  if (mipWidth == 0)
    mipWidth = 1;
  if (mipHeight == 0)
    mipHeight = 1;
  if (IsCompressedFormat(f)) {
    u32 bw, bh;
    FormatBlockFootprint(f, bw, bh);
    const u64 blocks_w = (mipWidth + bw - 1) / bw;
    const u64 blocks_h = (mipHeight + bh - 1) / bh;
    return blocks_w * blocks_h * FormatBlockBytes(f);
  }
  return static_cast<u64>(mipWidth) * mipHeight * FormatBlockSize(f);
}

bool IsDepthFormat(Format f) {
  switch (f) {
  case Format::D16_UNORM:
  case Format::D24_UNORM_S8_UINT:
  case Format::D32_FLOAT:
  case Format::D32_FLOAT_S8_UINT:
    return true;
  default:
    return false;
  }
}

u32 FormatBlockSize(Format f) {
  switch (f) {
  case Format::R8_UNORM:
  case Format::R8_SNORM:
  case Format::R8_UINT:
  case Format::R8_SINT:
    return 1;
  case Format::R8G8_UNORM:
  case Format::R8G8_SNORM:
  case Format::R8G8_UINT:
  case Format::R8G8_SINT:
  case Format::R16_FLOAT:
  case Format::R16_UNORM:
  case Format::R16_SNORM:
  case Format::R16_UINT:
  case Format::R16_SINT:
  case Format::D16_UNORM:
    return 2;
  case Format::R8G8B8A8_UNORM:
  case Format::R8G8B8A8_SNORM:
  case Format::R8G8B8A8_UINT:
  case Format::R8G8B8A8_SINT:
  case Format::R8G8B8A8_UNORM_SRGB:
  case Format::B8G8R8A8_UNORM:
  case Format::B8G8R8A8_UNORM_SRGB:
  case Format::R10G10B10A2_UNORM:
  case Format::R10G10B10A2_UINT:
  case Format::R11G11B10_FLOAT:
  case Format::R16G16_FLOAT:
  case Format::R16G16_UNORM:
  case Format::R16G16_SNORM:
  case Format::R16G16_UINT:
  case Format::R16G16_SINT:
  case Format::R32_FLOAT:
  case Format::R32_UINT:
  case Format::R32_SINT:
  case Format::D24_UNORM_S8_UINT:
  case Format::D32_FLOAT:
    return 4;
  case Format::R16G16B16A16_FLOAT:
  case Format::R16G16B16A16_UNORM:
  case Format::R16G16B16A16_UINT:
  case Format::R16G16B16A16_SINT:
  case Format::R32G32_FLOAT:
  case Format::R32G32_UINT:
  case Format::R32G32_SINT:
  case Format::D32_FLOAT_S8_UINT:
    return 8;
  case Format::R32G32B32_FLOAT:
  case Format::R32G32B32_UINT:
  case Format::R32G32B32_SINT:
    return 12;
  case Format::R32G32B32A32_FLOAT:
  case Format::R32G32B32A32_UINT:
  case Format::R32G32B32A32_SINT:
    return 16;
  /* Unknown or block-compressed formats have no single-pixel byte size. */
  case Format::UNKNOWN:
  default:
    return 0;
  }
}

} /* namespace mosaic::rhi::detail */
