#pragma once

#include <cstddef>
#include <deque>
#include <mutex>
#include <span>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/rhi/rhi_device.hpp>

namespace mosaic::gfx {

class FrameBuilder;

/// Thread-safe, timeline-fenced ring staging buffer helper wrapping mosaic::rhi::RhiDevice. Copies
/// CPU data into a host-visible Upload ring buffer (falling back to transient frame-retired
/// overflow upload buffers when a burst exceeds ring capacity), flushes each written range as it is
/// staged, records
/// CopyBuffer / CopyBufferToTexture commands on a CommandEncoder, and reclaims completed ring
/// slices and overflow buffers non-blockingly via GPU timeline queries.
/// The Stage functions only record copies: barriers are the caller's. Then submit with Submit, or
/// call Track for a frame. Either marks everything staged so far as belonging to that submission,
/// so do not leave staged copies in another, unsubmitted encoder at that moment. The device must
/// outlive the uploader.
class MOSAIC_GFX_API StagingUploader {
public:
  static constexpr u64 kDefaultCapacityBytes = 16ull * 1024ull * 1024ull; ///< Ring size.
  static constexpr u64 kBufferAlignment = 16ull;
  static constexpr u64 kTextureAlignment = 256ull;

  [[nodiscard]] static Result<StagingUploader> Create(rhi::RhiDevice &device,
                                                      u64 capacity_bytes = kDefaultCapacityBytes);

  StagingUploader() = default;
  StagingUploader(const StagingUploader &) = delete;
  StagingUploader &operator=(const StagingUploader &) = delete;
  StagingUploader(StagingUploader &&other) noexcept;
  StagingUploader &operator=(StagingUploader &&other) noexcept;
  ~StagingUploader();

  /// Rewinds the ring and destroys the overflow buffers. It does not wait: the caller must first
  /// know that submitted copies have completed.
  void Reset() noexcept;

  /// Ties everything staged by the time this frame is submitted to the frame's timeline point. Call
  /// it before RenderContext::EndFrame; the uploader must stay alive and unmoved until EndFrame
  /// returns.
  void Track(FrameBuilder &frame);

  /// Submits an encoder holding staged copies outside the frame loop and ties the staged bytes to
  /// the returned point. A failed submit leaves them pending.
  [[nodiscard]] Result<rhi::TimelinePoint> Submit(rhi::RhiDevice &device,
                                                  rhi::CommandEncoder &&encoder);

  /// Polls GPU timelines without blocking, advances the ring tail past all completed submissions,
  /// and destroys completed overflow staging buffers.
  void Reclaim(rhi::RhiDevice &device);

  /// Stages a CPU byte span into the upload ring (or a transient overflow buffer if the ring is
  /// full) and encodes a CopyBuffer to dst at dst_offset (bytes). Empty data is a no-op.
  [[nodiscard]] VoidResult StageBufferUpload(rhi::CommandEncoder &encoder, rhi::BufferHandle dst,
                                             u64 dst_offset, std::span<const u8> data);

  /// Stages raw texel or block-compressed bytes into the upload ring (or a transient overflow
  /// buffer if the ring is full) and encodes a CopyBufferToTexture for the whole width x height of
  /// the given mip and array layer, color aspect. dst must be in ImageLayout::TransferDestination.
  [[nodiscard]] VoidResult StageTextureUpload(rhi::CommandEncoder &encoder, rhi::TextureHandle dst,
                                              u32 width, u32 height, u32 mip, u32 array_layer,
                                              u64 byte_size, std::span<const u8> raw_bytes);

  /// Stages tightly packed texels for a sub-rectangle [x, x+width) x [y, y+height) into dst.
  /// dst must be in ImageLayout::TransferDestination.
  [[nodiscard]] VoidResult StageTextureRegionUpload(rhi::CommandEncoder &encoder,
                                                    rhi::TextureHandle dst, u32 x, u32 y, u32 width,
                                                    u32 height, u32 mip, u32 array_layer,
                                                    u64 byte_size, std::span<const u8> raw_bytes);

  /// StageTextureUpload of tightly packed RGBA8 texels (or another 4-byte format) into layer 0.
  [[nodiscard]] VoidResult StageTexture2DUpload(rhi::CommandEncoder &encoder,
                                                rhi::TextureHandle dst, u32 width, u32 height,
                                                u32 mip, std::span<const u8> rgba8);

  [[nodiscard]] u64 Capacity() const noexcept {
    std::scoped_lock lock(mutex_);
    return capacity_;
  }
  [[nodiscard]] u64 UsedBytes() const noexcept {
    std::scoped_lock lock(mutex_);
    return used_;
  }
  [[nodiscard]] rhi::BufferHandle StagingBuffer() const noexcept {
    std::scoped_lock lock(mutex_);
    return buffer_;
  }
  [[nodiscard]] u64 OverflowBufferCount() const noexcept {
    std::scoped_lock lock(mutex_);
    return static_cast<u64>(unmarked_overflow_.size() + pending_overflow_.size());
  }

private:
  struct PendingSlice {
    u64 end_offset = 0u;
    u64 bytes = 0u;
    rhi::TimelinePoint point{};
  };

  struct PendingOverflow {
    rhi::BufferHandle buffer{};
    rhi::TimelinePoint point{};
  };

  struct RingAllocation {
    u64 offset = 0u;
    u64 next_head = 0u;
    u64 consumed = 0u;
  };

  /// Tags all ring bytes and overflow buffers staged since the previous call with point.
  void MarkSubmitted(rhi::TimelinePoint point);
  StagingUploader(rhi::RhiDevice *device, rhi::BufferHandle buffer, std::span<std::byte> mapped,
                  u64 capacity) noexcept;
  void ReleaseLocked() noexcept;
  void ReclaimLocked(rhi::RhiDevice &device);
  [[nodiscard]] bool TryAllocate(u64 size, u64 alignment, RingAllocation &out) const noexcept;
  void CommitAllocation(const RingAllocation &alloc) noexcept;
  [[nodiscard]] Result<rhi::BufferHandle> AllocateOverflowLocked(std::span<const u8> payload);
  [[nodiscard]] VoidResult StageTextureUploadLocked(rhi::CommandEncoder &encoder,
                                                    rhi::TextureHandle dst, u32 x, u32 y, u32 width,
                                                    u32 height, u32 mip, u32 array_layer,
                                                    u64 byte_size, std::span<const u8> raw_bytes);

  mutable std::mutex mutex_{};
  rhi::RhiDevice *device_ = nullptr;
  rhi::BufferHandle buffer_{};
  std::span<std::byte> mapped_{};
  u64 capacity_ = 0u;
  u64 head_ = 0u;
  u64 tail_ = 0u;
  u64 used_ = 0u;
  u64 unmarked_bytes_ = 0u;
  std::deque<PendingSlice> pending_{};
  std::vector<rhi::BufferHandle> unmarked_overflow_{};
  std::deque<PendingOverflow> pending_overflow_{};
};

} // namespace mosaic::gfx
