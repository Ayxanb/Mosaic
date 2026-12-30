#pragma once

#include <span>
#include <string_view>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/rhi/rhi_device.hpp>

namespace mosaic::rhi {

/// Barriers of the frame graph name resources by graph resource id, not by handle. Buffers never
/// carry an ImageLayout.
struct TextureBarrierDesc {
  u32 resource_id = 0;
  PipelineStage src_stage = PipelineStage::None;
  PipelineStage dst_stage = PipelineStage::None;
  AccessFlags src_access = AccessFlags::None;
  AccessFlags dst_access = AccessFlags::None;
  ImageLayout old_layout = ImageLayout::Undefined;
  ImageLayout new_layout = ImageLayout::Undefined;
  u16 base_mip = 0;
  u16 mip_count = 0xFFFFu;
  u16 base_layer = 0;
  u16 layer_count = 0xFFFFu;
  /// First use of a transient resource whose alias slot has other occupants. The source scope is
  /// theirs, so it must be applied to all memory, not this image.
  bool aliasing = false;
};

struct BufferBarrierDesc {
  u32 resource_id = 0;
  PipelineStage src_stage = PipelineStage::None;
  PipelineStage dst_stage = PipelineStage::None;
  AccessFlags src_access = AccessFlags::None;
  AccessFlags dst_access = AccessFlags::None;
  u64 offset = 0;
  u64 size = ~0ull;
  bool aliasing = false; ///< As TextureBarrierDesc::aliasing.
};

/// An attachment a frame graph pass declares, handed to the sink. clear_depth 0 is the reverse-Z
/// far plane.
struct PassAttachmentDesc {
  u32 resource_id = 0;
  LoadOp load_op = LoadOp::DONT_CARE;
  StoreOp store_op = StoreOp::DONT_CARE;
  ImageLayout layout = ImageLayout::ColorAttachment;
  f32 clear_color[4] = {0.0f, 0.0f, 0.0f, 1.0f};
  f32 clear_depth = 0.0f; ///< Reverse-Z far plane.
};

/// Receives a compiled frame graph in execution order: each pass's barriers, then BeginPass, the
/// pass callback and EndPass. The Emit and pass calls return nothing, so an implementation reports
/// their errors from FinishFrame, which runs after the last pass. A failed pass callback calls
/// EndPass and then AbortFrame instead.
class IRhiCommandSink {
public:
  virtual ~IRhiCommandSink() = default;
  [[nodiscard]] virtual VoidResult FinishFrame() { return {}; }
  virtual void AbortFrame() {}

  virtual void EmitTextureBarrier(const TextureBarrierDesc &desc) = 0;
  virtual void EmitBufferBarrier(const BufferBarrierDesc &desc) = 0;
  virtual void BeginPass(std::string_view name, QueueType queue,
                         std::span<const PassAttachmentDesc> attachments) = 0;
  virtual void EndPass() = 0;
};

} // namespace mosaic::rhi
