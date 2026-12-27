#pragma once
#include <mosaic/rhi/types.hpp>
namespace mosaic::rhi::detail {
bool IsCompressedFormat(Format);
u32 FormatBlockBytes(Format);
void FormatBlockFootprint(Format, u32 &, u32 &);
u64 FormatMipSizeBytes(Format, u32, u32);
bool IsDepthFormat(Format);
u32 FormatBlockSize(Format);
} /* namespace mosaic::rhi::detail */
