#pragma once

#include <bit>
#include <cstring>

#include "rhi_copy.hpp"

namespace mosaic::rhi::detail {

inline bool BufferRange(const BufferDesc &buffer, BufferUsage usage, u64 offset, u64 size) {
  return Has(buffer.usage, usage) && InRange(buffer.size, offset, size);
}

inline bool MipRange(u32 available, u32 first, u32 count) {
  return first < available && (count == Remaining || (count && count <= available - first));
}

inline VoidResult ValidateSpirv(const ShaderDesc &desc) {
  constexpr u32 kHeaderBytes = 5u * sizeof(u32);
  const auto bytes = desc.bytecode;
  u32 magic = 0u;
  if (bytes.size() >= kHeaderBytes)
    std::memcpy(&magic, bytes.data(), sizeof(magic));
  if (desc.format != ShaderBinaryFormat::Spirv || magic != 0x07230203u ||
      bytes.size() % sizeof(u32) != 0u)
    return Invalid("Shader is not valid SPIR-V");
  return {};
}

/* `supported` has bit 1 << mode set for each mode the surface offers, and is never empty. Without
   a request for alpha a surface that has no Opaque mode takes its first one. */
inline CompositeAlpha SelectCompositeAlpha(u32 supported, CompositeAlpha requested) {
  const auto offers = [supported](CompositeAlpha mode) {
    return (supported & (1u << static_cast<u32>(mode))) != 0u;
  };
  if (offers(requested))
    return requested;
  if (requested != CompositeAlpha::Opaque && offers(CompositeAlpha::Inherit))
    return CompositeAlpha::Inherit;
  if (offers(CompositeAlpha::Opaque))
    return CompositeAlpha::Opaque;
  return static_cast<CompositeAlpha>(std::countr_zero(supported));
}

/* Distinct resources sharing heap memory; a resource does not alias itself. */
inline bool OverlappingPlacement(const Slot &a, const Slot &b) {
  return &a != &b && a.heap_size && b.heap_size && a.parent == b.parent &&
         a.heap_offset < b.heap_offset + b.heap_size && b.heap_offset < a.heap_offset + a.heap_size;
}
inline VoidResult ValidateOperation(const Operation &operation, std::span<Slot *const> slots) {
  const auto buffer = [&](size_t index) -> const BufferDesc & {
    return std::get<BufferDesc>(slots[index]->info);
  };
  const auto texture = [&](size_t index) -> const TextureDesc & {
    return std::get<TextureDesc>(slots[index]->info);
  };
  if (const auto *copy = std::get_if<BufferCopy>(&operation)) {
    if (!BufferRange(buffer(0), BufferUsage::TransferSource, copy->source_offset, copy->size) ||
        !BufferRange(buffer(1), BufferUsage::TransferDestination, copy->destination_offset,
                     copy->size))
      return Invalid("Buffer copy usage or range is invalid");
    if (OverlappingPlacement(*slots[0], *slots[1]))
      return Invalid("Copy source and destination alias the same memory");
  }
  if (const auto *copy = std::get_if<CopyTextureOp>(&operation)) {
    if (!Has(texture(0).usage, TextureUsage::TransferSource) ||
        !Has(texture(1).usage, TextureUsage::TransferDestination) ||
        texture(0).format != texture(1).format || texture(0).samples != texture(1).samples ||
        !ValidRegion(texture(0), copy->source) || !ValidRegion(texture(1), copy->destination))
      return Invalid("Texture copy usage, format or extent is invalid");
    if (OverlappingPlacement(*slots[0], *slots[1]))
      return Invalid("Copy source and destination alias the same memory");
  }
  if (const auto *blit = std::get_if<BlitTextureOp>(&operation)) {
    if (blit->filter != BlitFilter::Nearest &&
        (IsDepthFormat(texture(0).format) || IsDepthFormat(texture(1).format) ||
         IntegerFormat(texture(0).format) || IntegerFormat(texture(1).format)))
      return Invalid("Linear blit requires filterable color formats");
    if (!Has(texture(0).usage, TextureUsage::TransferSource) ||
        !Has(texture(1).usage, TextureUsage::TransferDestination) || texture(0).samples != 1 ||
        texture(1).samples != 1 || IsCompressedFormat(texture(0).format) ||
        IsCompressedFormat(texture(1).format) || !ValidRegion(texture(0), blit->source) ||
        !ValidRegion(texture(1), blit->destination))
      return Invalid("Texture blit usage, format or region is invalid");
    if (OverlappingPlacement(*slots[0], *slots[1]))
      return Invalid("Blit source and destination alias the same memory");
  }
  if (const auto *fill = std::get_if<FillBufferOp>(&operation)) {
    const auto &target = buffer(0);
    const bool whole = fill->size == WholeSize;
    if (!Has(target.usage, BufferUsage::TransferDestination) ||
        !InRange(target.size, fill->offset, whole ? 4 : fill->size))
      return Invalid("Buffer fill usage or range is invalid");
  }
  if (const auto *dispatch = std::get_if<DispatchIndirectOp>(&operation)) {
    if (!BufferRange(buffer(0), BufferUsage::Indirect, dispatch->offset, 12))
      return Invalid("Dispatch indirect buffer usage or range is invalid");
  }
  if (const auto *copy = std::get_if<CopyBufferTextureOp>(&operation)) {
    const auto &region = copy->region.texture;
    const auto &image = texture(1);
    if (image.samples != 1 || !ValidRegion(image, region) ||
        !Has(image.usage,
             copy->to_texture ? TextureUsage::TransferDestination : TextureUsage::TransferSource))
      return Invalid("Buffer-image copy texture usage or region is invalid");
    const auto block = Footprint(image.format, region.aspect);
    const u64 tight = Blocks(region.width, block.width) * block.bytes;
    const u64 rows = Blocks(region.height, block.height);
    const u64 row = copy->region.row_pitch ? copy->region.row_pitch : tight;
    u64 slice = row;
    if (!block.bytes || !row || !rows || !region.depth || row < tight || row % block.bytes ||
        row / block.bytes > U32_MAX / block.width || !Multiply(slice, rows))
      return Invalid("Invalid row pitch");
    if (copy->region.slice_pitch) {
      if (copy->region.slice_pitch < slice || copy->region.slice_pitch % row)
        return Invalid("Invalid slice pitch");
      slice = copy->region.slice_pitch;
    }
    u64 size = slice;
    const u64 tail = (rows - 1) * row + tight;
    if (slice / row > U32_MAX / block.height || !Multiply(size, region.depth - 1) ||
        size > WholeSize - tail)
      return Invalid("Copy pitch overflow");
    size += tail;
    if (copy->region.buffer_offset % std::max(block.bytes, IsDepthFormat(image.format) ? 4u : 1u) ||
        !BufferRange(buffer(0),
                     copy->to_texture ? BufferUsage::TransferSource
                                      : BufferUsage::TransferDestination,
                     copy->region.buffer_offset, size))
      return Invalid("Buffer-image copy buffer usage, range or alignment is invalid");
  }
  if (const auto *draw = std::get_if<IndirectOp>(&operation)) {
    if (!BufferRange(buffer(0), BufferUsage::Indirect, draw->offset,
                     u64(draw->count - 1) * draw->stride + 20) ||
        (slots.size() == 2 &&
         !BufferRange(buffer(1), BufferUsage::Indirect, draw->count_offset, 4)))
      return Invalid("Indirect buffer usage or range is invalid");
  }
  if (const auto *vertex = std::get_if<VertexOp>(&operation))
    if (!BufferRange(buffer(0), BufferUsage::Vertex, vertex->offset, 1))
      return Invalid("Invalid vertex buffer");
  if (const auto *index = std::get_if<IndexOp>(&operation))
    if (!BufferRange(buffer(0), BufferUsage::Index, index->offset,
                     index->format == IndexFormat::UINT16 ? 2 : 4))
      return Invalid("Invalid index buffer");
  if (const auto *barriers = std::get_if<Barriers>(&operation)) {
    size_t index = 0;
    for (const auto &barrier : barriers->buffers) {
      const auto size = buffer(index++).size;
      if (barrier.offset >= size || !barrier.size ||
          (barrier.size != WholeSize && !InRange(size, barrier.offset, barrier.size)))
        return Invalid("Buffer barrier range is invalid");
    }
    for (const auto &barrier : barriers->textures) {
      const auto &image = texture(index);
      const auto &range = barrier.range;
      if (range.aspects == ImageAspect{} || !Has(Aspects(image.format), range.aspects) ||
          !MipRange(image.mip_levels, range.first_mip, range.mip_count) ||
          !MipRange(image.array_layers, range.first_layer, range.layer_count) ||
          (range.aspects != Aspects(image.format) && IsDepthFormat(image.format)) ||
          ((barrier.old_layout == ImageLayout::Present ||
            barrier.new_layout == ImageLayout::Present) &&
           !slots[index]->wsi_image))
        return Invalid("Texture barrier layout or subresource range is invalid");
      ++index;
    }
  }
  if (const auto *rendering = std::get_if<RenderingDesc>(&operation)) {
    u32 samples = 0;
    size_t slot_index = 0;
    const auto check_att = [&](const RenderingAttachment &att, bool depth) -> VoidResult {
      const auto &image = texture(slot_index++);
      if ((att.stencil_load || att.stencil_store) &&
          !Has(Aspects(image.format), ImageAspect::Stencil))
        return Invalid("Stencil operations require a stencil format");
      if (image.depth != 1 || att.mip >= image.mip_levels || att.layer >= image.array_layers ||
          rendering->layers > image.array_layers - att.layer ||
          rendering->width > MipExtent(image.width, att.mip) ||
          rendering->height > MipExtent(image.height, att.mip) ||
          (samples && samples != image.samples) ||
          !Has(image.usage,
               depth ? TextureUsage::DepthStencilAttachment : TextureUsage::ColorAttachment))
        return Invalid("Rendering attachment usage, slice, extent or samples are invalid");
      samples = image.samples;
      if (att.resolve_texture) {
        const auto &res = texture(slot_index++);
        if (image.samples <= 1 || res.samples != 1 || res.depth != 1 ||
            res.format != image.format || att.resolve_mip >= res.mip_levels ||
            att.resolve_layer >= res.array_layers ||
            rendering->layers > res.array_layers - att.resolve_layer ||
            rendering->width > MipExtent(res.width, att.resolve_mip) ||
            rendering->height > MipExtent(res.height, att.resolve_mip) ||
            !Has(res.usage,
                 depth ? TextureUsage::DepthStencilAttachment : TextureUsage::ColorAttachment))
          return Invalid("Rendering resolve attachment usage, format, slice or "
                         "samples invalid");
      }
      return {};
    };
    for (const auto &color : rendering->colors)
      if (auto r = check_att(color, false); !r)
        return r;
    if (rendering->depth_stencil)
      if (auto r = check_att(*rendering->depth_stencil, true); !r)
        return r;
  }
  return {};
}
} /* namespace mosaic::rhi::detail */
