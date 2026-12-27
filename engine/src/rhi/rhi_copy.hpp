#pragma once

#include <algorithm>

#include "format_info.hpp"
#include "rhi_backend.hpp"

namespace mosaic::rhi::detail {

inline bool IntegerFormat(Format f) {
  switch (f) {
  case Format::R8_UINT:
  case Format::R8_SINT:
  case Format::R8G8_UINT:
  case Format::R8G8_SINT:
  case Format::R8G8B8A8_UINT:
  case Format::R8G8B8A8_SINT:
  case Format::R10G10B10A2_UINT:
  case Format::R16_UINT:
  case Format::R16_SINT:
  case Format::R16G16_UINT:
  case Format::R16G16_SINT:
  case Format::R16G16B16A16_UINT:
  case Format::R16G16B16A16_SINT:
  case Format::R32_UINT:
  case Format::R32_SINT:
  case Format::R32G32_UINT:
  case Format::R32G32_SINT:
  case Format::R32G32B32_UINT:
  case Format::R32G32B32_SINT:
  case Format::R32G32B32A32_UINT:
  case Format::R32G32B32A32_SINT:
    return true;
  default:
    return false;
  }
}
struct BlockFootprint {
  u32 width = 1, height = 1, bytes = 0;
};
inline BlockFootprint Footprint(Format format, ImageAspect aspect = ImageAspect::Color) {
  BlockFootprint block;
  if (IsCompressedFormat(format)) {
    FormatBlockFootprint(format, block.width, block.height);
    block.bytes = FormatBlockBytes(format);
  } else if (aspect == ImageAspect::Stencil) {
    block.bytes = 1;
  } else if (aspect == ImageAspect::Depth) {
    block.bytes = format == Format::D16_UNORM ? 2 : 4;
  } else {
    block.bytes = FormatBlockSize(format);
  }
  return block;
}
inline u64 Blocks(u32 texels, u32 block) { return (u64(texels) + block - 1) / block; }
inline u32 MipExtent(u32 base, u32 mip) { return std::max(1u, base >> mip); }
inline bool InRange(u64 total, u64 offset, u64 length) {
  return offset <= total && length <= total - offset;
}
inline ImageAspect Aspects(Format format) {
  if (format == Format::D24_UNORM_S8_UINT || format == Format::D32_FLOAT_S8_UINT)
    return ImageAspect::Depth | ImageAspect::Stencil;
  return IsDepthFormat(format) ? ImageAspect::Depth : ImageAspect::Color;
}
inline bool ValidRegion(const TextureDesc &desc, const TextureRegion &region) {
  if (region.mip >= desc.mip_levels || region.layer >= desc.array_layers ||
      (region.aspect != ImageAspect::Color && region.aspect != ImageAspect::Depth &&
       region.aspect != ImageAspect::Stencil) ||
      !Has(Aspects(desc.format), region.aspect))
    return false;
  const auto block = Footprint(desc.format, region.aspect);
  const u32 width = MipExtent(desc.width, region.mip);
  const u32 height = MipExtent(desc.height, region.mip);
  return InRange(width, region.x, region.width) && InRange(height, region.y, region.height) &&
         InRange(MipExtent(desc.depth, region.mip), region.z, region.depth) &&
         region.x % block.width == 0 && region.y % block.height == 0 &&
         (region.width % block.width == 0 || region.width == width - region.x) &&
         (region.height % block.height == 0 || region.height == height - region.y);
}
inline bool Multiply(u64 &value, u64 multiplier) {
  if (multiplier && value > WholeSize / multiplier)
    return false;
  value *= multiplier;
  return true;
}
} /* namespace mosaic::rhi::detail */
