#include "rhi_backend.hpp"

#include <cmath>

namespace mosaic::rhi {

using namespace detail;
using Ref = EncoderState::Reference;

namespace {
bool ReadyForDraw(const EncoderState *state, bool indexed) {
  return state && state->rendering && state->compute_pipeline == false &&
         (!indexed || state->index_bound);
}
bool TransferLayout(ImageLayout layout, bool source) {
  return layout == ImageLayout::General ||
         layout == (source ? ImageLayout::TransferSource : ImageLayout::TransferDestination);
}
bool Region(const TextureRegion &region) { return region.width && region.height && region.depth; }
bool Indirect(u64 offset, u32 count, u32 stride) {
  return count && stride >= 20 && stride % 4 == 0 && offset % 4 == 0;
}
} /* namespace */

CommandEncoder::CommandEncoder(std::unique_ptr<EncoderState> state) : state_(std::move(state)) {}
CommandEncoder::CommandEncoder(CommandEncoder &&) noexcept = default;
CommandEncoder &CommandEncoder::operator=(CommandEncoder &&) noexcept = default;
CommandEncoder::~CommandEncoder() = default;

VoidResult CommandEncoder::BeginRendering(const RenderingDesc &desc) {
  if (!state_ || state_->queue != QueueType::Graphics || state_->rendering || !desc.width ||
      !desc.height || !desc.layers || desc.colors.size() > 8)
    return Invalid("Invalid rendering scope");
  std::array<Ref, 18> refs{};
  size_t count = 0;
  for (const auto &color : desc.colors) {
    if (color.layout != ImageLayout::ColorAttachment && color.layout != ImageLayout::General)
      return Invalid("Invalid color attachment layout");
    refs[count++] = {color.texture.Bits(), ResourceKind::Texture};
    if (color.resolve_texture) {
      if (color.resolve_layout != ImageLayout::ColorAttachment &&
          color.resolve_layout != ImageLayout::General)
        return Invalid("Invalid color resolve attachment layout");
      refs[count++] = {color.resolve_texture.Bits(), ResourceKind::Texture};
    }
  }
  for (const auto &color : desc.colors)
    if (color.stencil_load || color.stencil_store ||
        color.depth_resolve != DepthResolveMode::SampleZero)
      return Invalid("Color attachments have no depth or stencil operations");
  if (desc.depth_stencil) {
    const auto resolve = desc.depth_stencil->depth_resolve;
    if (resolve != DepthResolveMode::SampleZero) {
      const auto &caps = state_->device.backend->caps;
      if (!desc.depth_stencil->resolve_texture || resolve > DepthResolveMode::Max ||
          !(resolve == DepthResolveMode::Min ? caps.depth_resolve_min : caps.depth_resolve_max))
        return Invalid("Depth resolve mode needs a resolve target and device support");
    }
    const auto layout = desc.depth_stencil->layout;
    if (layout != ImageLayout::DepthStencilAttachment &&
        layout != ImageLayout::DepthStencilReadOnly && layout != ImageLayout::General)
      return Invalid("Invalid depth/stencil attachment layout");
    refs[count++] = {desc.depth_stencil->texture.Bits(), ResourceKind::Texture};
    if (desc.depth_stencil->resolve_texture) {
      const auto rlayout = desc.depth_stencil->resolve_layout;
      if (rlayout != ImageLayout::DepthStencilAttachment && rlayout != ImageLayout::General)
        return Invalid("Invalid depth/stencil resolve attachment layout");
      refs[count++] = {desc.depth_stencil->resolve_texture.Bits(), ResourceKind::Texture};
    }
  }
  auto result = state_->Record(desc, {refs.data(), count});
  if (result)
    state_->rendering = true;
  return result;
}
VoidResult CommandEncoder::EndRendering() {
  if (!state_ || !state_->rendering)
    return Invalid("No active rendering scope");
  auto result = state_->Record(EndRenderingOp{});
  if (result)
    state_->rendering = false;
  return result;
}
VoidResult CommandEncoder::Barrier(const Barriers &desc) {
  if (!state_ || state_->rendering)
    return Invalid("Barrier requires an encoder outside rendering");
  /* Small-buffer fast path avoids heap allocation for up to 16 barriers. */
  const size_t total = desc.buffers.size() + desc.textures.size();
  std::array<Ref, 16> inline_refs{};
  std::vector<Ref> large_refs;
  std::span<Ref> refs{inline_refs};
  if (total > inline_refs.size()) {
    large_refs.resize(total);
    refs = large_refs;
  }
  size_t count = 0;
  for (const auto &buffer : desc.buffers)
    refs[count++] = {buffer.buffer.Bits(), ResourceKind::Buffer};
  for (const auto &texture : desc.textures) {
    if (texture.new_layout == ImageLayout::Undefined || !texture.range.mip_count ||
        !texture.range.layer_count)
      return Invalid("Invalid image barrier");
    refs[count++] = {texture.texture.Bits(), ResourceKind::Texture};
  }
  return state_->Record(desc, refs.first(count));
}
VoidResult CommandEncoder::BindPipeline(PipelineHandle pipeline) {
  if (!state_ || state_->queue == QueueType::Transfer)
    return Invalid("Queue cannot bind a pipeline");
  if (state_->device.lost.load(std::memory_order_acquire))
    return state_->device.Lost();
  const Ref ref{pipeline.Bits(), ResourceKind::Pipeline};
  const size_t prev_refs = state_->references.size();
  auto pinned = state_->AcquirePin(ref);
  if (!pinned)
    return std::unexpected(pinned.error());
  const bool compute = std::get<bool>(pinned->slot->info);
  if ((!compute && state_->queue != QueueType::Graphics) || (compute && state_->rendering)) {
    state_->RollbackPins(prev_refs);
    return Invalid("Pipeline is incompatible with the encoder");
  }
  NativeObject *native_pipeline = pinned->slot->native.get();
  auto result = state_->device.Observe(state_->device.backend->Record(
      *state_->native, BindPipelineOp{compute}, {&native_pipeline, 1}));
  if (result)
    state_->compute_pipeline = compute;
  return result;
}
VoidResult CommandEncoder::PushConstants(u32 offset, std::span<const std::byte> bytes) {
  if (!state_ || !state_->compute_pipeline.has_value() || bytes.empty() || offset % 4 ||
      bytes.size() % 4 || offset > MaxPushConstants || bytes.size() > MaxPushConstants - offset)
    return Invalid("Invalid push constant range or pipeline");
  return state_->Record(PushConstantsOp{offset, bytes});
}
VoidResult CommandEncoder::BindVertexBuffer(u32 slot, BufferHandle buffer, u64 offset) {
  if (!state_ || state_->queue != QueueType::Graphics)
    return Invalid("Vertex binding requires a graphics queue");
  const Ref ref{buffer.Bits(), ResourceKind::Buffer};
  return state_->Record(VertexOp{slot, offset}, {&ref, 1});
}
VoidResult CommandEncoder::BindIndexBuffer(BufferHandle buffer, IndexFormat format, u64 offset) {
  if (!state_ || state_->queue != QueueType::Graphics || format >= IndexFormat::COUNT ||
      offset % (format == IndexFormat::UINT16 ? 2 : 4))
    return Invalid("Invalid index binding");
  const Ref ref{buffer.Bits(), ResourceKind::Buffer};
  auto result = state_->Record(IndexOp{format, offset}, {&ref, 1});
  if (result)
    state_->index_bound = true;
  return result;
}
VoidResult CommandEncoder::SetViewport(const Viewport &viewport) {
  if (!state_ || state_->queue != QueueType::Graphics || !std::isfinite(viewport.x) ||
      !std::isfinite(viewport.y) || !std::isfinite(viewport.w) || !std::isfinite(viewport.h) ||
      viewport.w <= 0 || viewport.h == 0 || !(viewport.min_depth >= 0 && viewport.min_depth <= 1) ||
      !(viewport.max_depth >= 0 && viewport.max_depth <= 1))
    return Invalid("Invalid viewport");
  return state_->Record(viewport);
}
VoidResult CommandEncoder::SetScissor(const Scissor &scissor) {
  if (!state_ || state_->queue != QueueType::Graphics || scissor.left < 0 || scissor.top < 0 ||
      scissor.right < u32(scissor.left) || scissor.bottom < u32(scissor.top))
    return Invalid("Invalid scissor");
  return state_->Record(scissor);
}
VoidResult CommandEncoder::Draw(u32 vertices, u32 instances, u32 first_vertex, u32 first_instance) {
  if (!ReadyForDraw(state_.get(), false))
    return Invalid("Draw requires rendering and a graphics pipeline");
  return state_->Record(DrawOp{vertices, instances, first_vertex, first_instance});
}
VoidResult CommandEncoder::DrawIndexed(u32 indices, u32 instances, u32 first_index,
                                       i32 vertex_offset, u32 first_instance) {
  if (!ReadyForDraw(state_.get(), true))
    return Invalid("Indexed draw requires rendering, a graphics pipeline and indices");
  return state_->Record(
      DrawIndexedOp{indices, instances, first_index, vertex_offset, first_instance});
}
VoidResult CommandEncoder::DrawIndexedIndirect(BufferHandle args, u64 offset, u32 count,
                                               u32 stride) {
  if (!ReadyForDraw(state_.get(), true) || !Indirect(offset, count, stride))
    return Invalid("Invalid indexed indirect draw");
  const Ref ref{args.Bits(), ResourceKind::Buffer};
  return state_->Record(IndirectOp{offset, 0, count, stride}, {&ref, 1});
}
VoidResult CommandEncoder::DrawIndexedIndirectCount(BufferHandle args, u64 offset,
                                                    BufferHandle counter, u64 count_offset,
                                                    u32 count, u32 stride) {
  if (!ReadyForDraw(state_.get(), true) || !Indirect(offset, count, stride) || count_offset % 4)
    return Invalid("Invalid indexed indirect count draw");
  const Ref refs[] = {{args.Bits(), ResourceKind::Buffer}, {counter.Bits(), ResourceKind::Buffer}};
  return state_->Record(IndirectOp{offset, count_offset, count, stride}, refs);
}
VoidResult CommandEncoder::Dispatch(u32 x, u32 y, u32 z) {
  if (!state_ || state_->rendering || state_->compute_pipeline != true)
    return Invalid("Dispatch requires a compute pipeline outside rendering");
  return state_->Record(DispatchOp{x, y, z});
}
VoidResult CommandEncoder::DispatchIndirect(BufferHandle args, u64 offset) {
  if (!state_ || state_->rendering || state_->compute_pipeline != true || offset % 4)
    return Invalid("Invalid indirect dispatch");
  const Ref ref{args.Bits(), ResourceKind::Buffer};
  return state_->Record(DispatchIndirectOp{offset}, {&ref, 1});
}
VoidResult CommandEncoder::CopyBuffer(BufferHandle source, BufferHandle destination,
                                      const BufferCopy &copy) {
  if (!state_ || state_->rendering || !copy.size ||
      (source == destination && (copy.source_offset >= copy.destination_offset
                                     ? copy.source_offset - copy.destination_offset
                                     : copy.destination_offset - copy.source_offset) < copy.size))
    return Invalid("Invalid buffer copy");
  const Ref refs[] = {{source.Bits(), ResourceKind::Buffer},
                      {destination.Bits(), ResourceKind::Buffer}};
  return state_->Record(copy, refs);
}
VoidResult CommandEncoder::CopyTexture(TextureHandle source, ImageLayout source_layout,
                                       TextureHandle destination, ImageLayout destination_layout,
                                       const TextureRegion &src, const TextureRegion &dst) {
  if (!state_ || state_->rendering || !TransferLayout(source_layout, true) ||
      !TransferLayout(destination_layout, false) || !Region(src) || src.aspect != dst.aspect ||
      src.width != dst.width || src.height != dst.height || src.depth != dst.depth ||
      source == destination)
    return Invalid("Invalid texture copy");
  const Ref refs[] = {{source.Bits(), ResourceKind::Texture},
                      {destination.Bits(), ResourceKind::Texture}};
  return state_->Record(CopyTextureOp{source_layout, destination_layout, src, dst}, refs);
}
VoidResult CommandEncoder::BlitTexture(TextureHandle source, ImageLayout source_layout,
                                       TextureHandle destination, ImageLayout destination_layout,
                                       const TextureRegion &src, const TextureRegion &dst,
                                       BlitFilter filter) {
  if (!state_ || state_->queue != QueueType::Graphics || state_->rendering ||
      !TransferLayout(source_layout, true) || !TransferLayout(destination_layout, false) ||
      !Region(src) || !Region(dst) || src.aspect != dst.aspect ||
      (source == destination && src.mip == dst.mip && src.layer == dst.layer))
    return Invalid("Invalid texture blit");
  const Ref refs[] = {{source.Bits(), ResourceKind::Texture},
                      {destination.Bits(), ResourceKind::Texture}};
  return state_->Record(BlitTextureOp{source_layout, destination_layout, src, dst, filter}, refs);
}
VoidResult CommandEncoder::FillBuffer(BufferHandle buffer, u64 offset, u64 size, u32 value) {
  if (!state_ || state_->rendering || offset % 4 || (size != WholeSize && (!size || size % 4)))
    return Invalid("Invalid buffer fill");
  const Ref ref{buffer.Bits(), ResourceKind::Buffer};
  return state_->Record(FillBufferOp{offset, size, value}, {&ref, 1});
}
VoidResult CommandEncoder::CopyBufferToTexture(BufferHandle buffer, TextureHandle texture,
                                               ImageLayout layout, const BufferTextureCopy &copy) {
  if (!state_ || state_->rendering || !TransferLayout(layout, false) || !Region(copy.texture))
    return Invalid("Invalid buffer-to-texture copy");
  const Ref refs[] = {{buffer.Bits(), ResourceKind::Buffer},
                      {texture.Bits(), ResourceKind::Texture}};
  return state_->Record(CopyBufferTextureOp{layout, copy, true}, refs);
}
VoidResult CommandEncoder::CopyTextureToBuffer(TextureHandle texture, ImageLayout layout,
                                               BufferHandle buffer, const BufferTextureCopy &copy) {
  if (!state_ || state_->rendering || !TransferLayout(layout, true) || !Region(copy.texture))
    return Invalid("Invalid texture-to-buffer copy");
  const Ref refs[] = {{buffer.Bits(), ResourceKind::Buffer},
                      {texture.Bits(), ResourceKind::Texture}};
  return state_->Record(CopyBufferTextureOp{layout, copy, false}, refs);
}
VoidResult CommandEncoder::BeginDebugLabel(std::string_view name, std::array<f32, 4> color) {
  if (!state_ || name.empty())
    return Invalid("Invalid debug label");
  return state_->Record(BeginLabelOp{name, color});
}
VoidResult CommandEncoder::EndDebugLabel() {
  if (!state_)
    return Invalid("Missing encoder");
  return state_->Record(EndLabelOp{});
}
VoidResult CommandEncoder::BeginTimestamp(std::string_view label) {
  if (!state_ || label.empty())
    return Invalid("Invalid timestamp label");
  return state_->Record(BeginTimestampOp{label});
}
VoidResult CommandEncoder::EndTimestamp() {
  if (!state_)
    return Invalid("Missing encoder");
  return state_->Record(EndTimestampOp{});
}
VoidResult CommandEncoder::UseResource(BufferHandle h) {
  return state_ ? state_->Use({h.Bits(), ResourceKind::Buffer}) : Invalid("Missing encoder");
}
VoidResult CommandEncoder::UseResource(TextureHandle h) {
  return state_ ? state_->Use({h.Bits(), ResourceKind::Texture}) : Invalid("Missing encoder");
}
VoidResult CommandEncoder::UseResource(SamplerHandle h) {
  return state_ ? state_->Use({h.Bits(), ResourceKind::Sampler}) : Invalid("Missing encoder");
}
VoidResult CommandEncoder::UseResource(TextureViewHandle h) {
  return state_ ? state_->Use({h.Bits(), ResourceKind::TextureView}) : Invalid("Missing encoder");
}
} /* namespace mosaic::rhi */
