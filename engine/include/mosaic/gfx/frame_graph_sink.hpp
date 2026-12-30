#pragma once

#include <span>
#include <string_view>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/base/export.hpp>
#include <mosaic/rhi/rhi_contract.hpp>
#include <mosaic/rhi/rhi_device.hpp>

namespace mosaic::gfx {

/// Bridges compiled mosaic::gfx::FrameGraph barriers onto rhi::CommandEncoder Synchronization2
/// barriers using per-frame resource-id to RHI handle bindings for both color and depth/stencil
/// textures and indirect buffers, and wraps each pass in a debug label of its name. Barriers for
/// unbound resource ids are dropped, and it begins no rendering. The first encoder error is kept
/// and returned by FinishFrame until Reset. The encoder is borrowed.
class MOSAIC_GFX_API FrameGraphSink final : public rhi::IRhiCommandSink {
public:
  struct BoundTexture {
    rhi::TextureHandle handle{};
    bool is_depth = false;
    bool has_stencil = false;
  };

  struct BoundBuffer {
    rhi::BufferHandle handle{};
    bool is_indirect = false;
  };

  FrameGraphSink() noexcept = default;
  explicit FrameGraphSink(rhi::CommandEncoder &encoder) noexcept : encoder_(&encoder) {}

  /// Rebinds the active command encoder and clears per-frame resource bindings, pending barriers,
  /// error state, and counters while retaining vector capacity.
  void Reset(rhi::CommandEncoder *encoder = nullptr) noexcept;

  void BindTexture(u32 resource_id, rhi::TextureHandle texture, bool is_depth = false,
                   bool has_stencil = false);
  void BindBuffer(u32 resource_id, rhi::BufferHandle buffer, bool is_indirect = false);
  void ClearBindings() noexcept;

  void EmitTextureBarrier(const rhi::TextureBarrierDesc &desc) override;
  void EmitBufferBarrier(const rhi::BufferBarrierDesc &desc) override;
  void BeginPass(std::string_view name, rhi::QueueType queue,
                 std::span<const rhi::PassAttachmentDesc> attachments) override;
  void EndPass() override;
  [[nodiscard]] VoidResult FinishFrame() override;
  void AbortFrame() override;

  /// Counters since Reset. Barriers are batched and flushed at the next BeginPass or FinishFrame.
  [[nodiscard]] u32 EmittedTextureBarrierCount() const noexcept { return tex_barrier_count_; }
  [[nodiscard]] u32 EmittedBufferBarrierCount() const noexcept { return buf_barrier_count_; }
  /// The batch of the latest flush; valid until the next one or Reset.
  [[nodiscard]] std::span<const rhi::TextureBarrier> LastFlushedTextureBarriers() const noexcept {
    return last_flushed_tex_;
  }
  [[nodiscard]] std::span<const rhi::BufferBarrier> LastFlushedBufferBarriers() const noexcept {
    return last_flushed_buf_;
  }
  /// Global barriers for aliased memory, flushed with the two above.
  [[nodiscard]] std::span<const rhi::MemoryBarrier> LastFlushedMemoryBarriers() const noexcept {
    return last_flushed_mem_;
  }
  [[nodiscard]] u32 EmittedDebugLabelCount() const noexcept { return label_count_; }

private:
  void FlushPendingBarriers();

  rhi::CommandEncoder *encoder_ = nullptr;
  std::vector<BoundTexture> textures_{};
  std::vector<BoundBuffer> buffers_{};
  std::vector<rhi::TextureBarrier> pending_tex_{};
  std::vector<rhi::BufferBarrier> pending_buf_{};
  std::vector<rhi::TextureBarrier> last_flushed_tex_{};
  std::vector<rhi::BufferBarrier> last_flushed_buf_{};
  std::vector<rhi::MemoryBarrier> pending_mem_{};
  std::vector<rhi::MemoryBarrier> last_flushed_mem_{};
  u32 label_count_ = 0u;
  bool label_open_ = false;
  u32 tex_barrier_count_ = 0u;
  u32 buf_barrier_count_ = 0u;
  VoidResult last_error_{};
};

} // namespace mosaic::gfx
