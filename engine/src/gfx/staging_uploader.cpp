#include <mosaic/gfx/staging_uploader.hpp>

#include <mosaic/gfx/render_context.hpp>

#include <array>
#include <cstring>
#include <utility>

namespace mosaic::gfx {

StagingUploader::StagingUploader(rhi::RhiDevice *device, rhi::BufferHandle buffer,
                                 std::span<std::byte> mapped, u64 capacity) noexcept
    : device_(device), buffer_(buffer), mapped_(mapped), capacity_(capacity), head_(0u), tail_(0u),
      used_(0u), unmarked_bytes_(0u) {}

StagingUploader::StagingUploader(StagingUploader &&other) noexcept {
  std::scoped_lock lock(other.mutex_);
  device_ = std::exchange(other.device_, nullptr);
  buffer_ = std::exchange(other.buffer_, rhi::BufferHandle{});
  mapped_ = std::exchange(other.mapped_, std::span<std::byte>{});
  capacity_ = std::exchange(other.capacity_, 0u);
  head_ = std::exchange(other.head_, 0u);
  tail_ = std::exchange(other.tail_, 0u);
  used_ = std::exchange(other.used_, 0u);
  unmarked_bytes_ = std::exchange(other.unmarked_bytes_, 0u);
  pending_ = std::move(other.pending_);
  other.pending_.clear();
  unmarked_overflow_ = std::move(other.unmarked_overflow_);
  other.unmarked_overflow_.clear();
  pending_overflow_ = std::move(other.pending_overflow_);
  other.pending_overflow_.clear();
}

StagingUploader &StagingUploader::operator=(StagingUploader &&other) noexcept {
  if (this != &other) {
    std::scoped_lock lock(mutex_, other.mutex_);
    ReleaseLocked();
    device_ = std::exchange(other.device_, nullptr);
    buffer_ = std::exchange(other.buffer_, rhi::BufferHandle{});
    mapped_ = std::exchange(other.mapped_, std::span<std::byte>{});
    capacity_ = std::exchange(other.capacity_, 0u);
    head_ = std::exchange(other.head_, 0u);
    tail_ = std::exchange(other.tail_, 0u);
    used_ = std::exchange(other.used_, 0u);
    unmarked_bytes_ = std::exchange(other.unmarked_bytes_, 0u);
    pending_ = std::move(other.pending_);
    other.pending_.clear();
    unmarked_overflow_ = std::move(other.unmarked_overflow_);
    other.unmarked_overflow_.clear();
    pending_overflow_ = std::move(other.pending_overflow_);
    other.pending_overflow_.clear();
  }
  return *this;
}

StagingUploader::~StagingUploader() {
  std::scoped_lock lock(mutex_);
  ReleaseLocked();
}

void StagingUploader::ReleaseLocked() noexcept {
  if (device_ != nullptr) {
    for (rhi::BufferHandle overflow : unmarked_overflow_) {
      if (overflow) {
        (void)device_->Destroy(overflow);
      }
    }
    for (const PendingOverflow &entry : pending_overflow_) {
      if (entry.buffer) {
        (void)device_->Destroy(entry.buffer);
      }
    }
    if (buffer_) {
      (void)device_->Destroy(buffer_);
    }
  }
  device_ = nullptr;
  buffer_ = rhi::BufferHandle{};
  mapped_ = {};
  capacity_ = 0u;
  head_ = 0u;
  tail_ = 0u;
  used_ = 0u;
  unmarked_bytes_ = 0u;
  pending_.clear();
  unmarked_overflow_.clear();
  pending_overflow_.clear();
}

Result<StagingUploader> StagingUploader::Create(rhi::RhiDevice &device, u64 capacity_bytes) {
  if (capacity_bytes == 0u) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "StagingUploader::Create: capacity_bytes must be greater than zero",
    });
  }

  rhi::BufferDesc desc;
  desc.size = capacity_bytes;
  desc.usage = rhi::BufferUsage::TransferSource;
  desc.memory = rhi::MemoryAccess::Upload;
  desc.debug_name = "StagingUploader";

  auto buffer_res = device.CreateBuffer(desc);
  if (!buffer_res) {
    return std::unexpected(buffer_res.error());
  }

  auto mapped_res = device.MapBuffer(*buffer_res);
  if (!mapped_res) {
    (void)device.Destroy(*buffer_res);
    return std::unexpected(mapped_res.error());
  }

  if (mapped_res->size() < capacity_bytes) {
    (void)device.Destroy(*buffer_res);
    return std::unexpected(Error{
        ErrorCategory::DeviceFailure,
        "StagingUploader::Create: mapped staging span smaller than requested "
        "capacity",
    });
  }

  return StagingUploader(&device, *buffer_res, *mapped_res, capacity_bytes);
}

void StagingUploader::Reset() noexcept {
  std::scoped_lock lock(mutex_);
  if (device_ != nullptr) {
    for (rhi::BufferHandle overflow : unmarked_overflow_) {
      if (overflow) {
        (void)device_->Destroy(overflow);
      }
    }
    for (const PendingOverflow &entry : pending_overflow_) {
      if (entry.buffer) {
        (void)device_->Destroy(entry.buffer);
      }
    }
  }
  head_ = 0u;
  tail_ = 0u;
  used_ = 0u;
  unmarked_bytes_ = 0u;
  pending_.clear();
  unmarked_overflow_.clear();
  pending_overflow_.clear();
}

void StagingUploader::Track(FrameBuilder &frame) {
  frame.OnSubmitted([this](rhi::TimelinePoint point) { MarkSubmitted(point); });
}

Result<rhi::TimelinePoint> StagingUploader::Submit(rhi::RhiDevice &device,
                                                   rhi::CommandEncoder &&encoder) {
  auto point = device.Submit(std::move(encoder));
  if (point) {
    MarkSubmitted(*point);
  }
  return point;
}

void StagingUploader::MarkSubmitted(rhi::TimelinePoint point) {
  std::scoped_lock lock(mutex_);
  if (unmarked_bytes_ > 0u) {
    pending_.push_back(PendingSlice{
        .end_offset = head_,
        .bytes = unmarked_bytes_,
        .point = point,
    });
    unmarked_bytes_ = 0u;
  }

  for (rhi::BufferHandle overflow : unmarked_overflow_) {
    if (overflow) {
      pending_overflow_.push_back(PendingOverflow{
          .buffer = overflow,
          .point = point,
      });
    }
  }
  unmarked_overflow_.clear();
}

void StagingUploader::Reclaim(rhi::RhiDevice &device) {
  std::scoped_lock lock(mutex_);
  ReclaimLocked(device);
}

void StagingUploader::ReclaimLocked(rhi::RhiDevice &device) {
  if (pending_.empty() && pending_overflow_.empty()) {
    return;
  }

  std::array<bool, 3> queried{false, false, false};
  std::array<u64, 3> completed{0u, 0u, 0u};

  auto query_queue = [&](rhi::QueueType queue, u64 &out_value) -> bool {
    const size_t q_idx = static_cast<size_t>(queue);
    if (q_idx >= queried.size()) {
      return false;
    }
    if (!queried[q_idx]) {
      queried[q_idx] = true;
      auto q_res = device.QueryTimeline(queue);
      if (!q_res) {
        return false;
      }
      completed[q_idx] = *q_res;
    }
    out_value = completed[q_idx];
    return true;
  };

  while (!pending_.empty()) {
    const PendingSlice &front = pending_.front();
    u64 done = 0u;
    if (!query_queue(front.point.queue, done) || done < front.point.value) {
      break;
    }
    tail_ = front.end_offset;
    used_ = (used_ >= front.bytes) ? (used_ - front.bytes) : 0u;
    pending_.pop_front();
  }

  if (used_ == 0u && unmarked_bytes_ == 0u && pending_.empty()) {
    head_ = 0u;
    tail_ = 0u;
  }

  while (!pending_overflow_.empty()) {
    const PendingOverflow &front = pending_overflow_.front();
    u64 done = 0u;
    if (!query_queue(front.point.queue, done) || done < front.point.value) {
      break;
    }
    if (front.buffer) {
      (void)device.Destroy(front.buffer);
    }
    pending_overflow_.pop_front();
  }
}

bool StagingUploader::TryAllocate(u64 size, u64 alignment, RingAllocation &out) const noexcept {
  if (size == 0u || capacity_ == 0u || size > capacity_ || used_ >= capacity_) {
    return false;
  }

  if (head_ >= tail_) {
    /* Try placing contiguously in [head_, capacity_). */
    const u64 aligned = AlignUp(head_, alignment);
    if (aligned <= capacity_ && size <= capacity_ - aligned) {
      const u64 end = aligned + size;
      out.offset = aligned;
      out.next_head = (end == capacity_) ? 0u : end;
      out.consumed = (aligned - head_) + size;
      return out.consumed <= capacity_ - used_;
    }

    /* Pad to end of buffer and wrap to offset 0 if [0, tail_) fits size. */
    if (size <= tail_) {
      const u64 wrap_pad = capacity_ - head_;
      out.offset = 0u;
      out.next_head = size;
      out.consumed = wrap_pad + size;
      return out.consumed <= capacity_ - used_;
    }
    return false;
  }

  /* Wrapped state: free space is [head_, tail_). */
  const u64 aligned = AlignUp(head_, alignment);
  if (aligned <= tail_ && size <= tail_ - aligned) {
    out.offset = aligned;
    out.next_head = aligned + size;
    out.consumed = (aligned - head_) + size;
    return out.consumed <= capacity_ - used_;
  }
  return false;
}

void StagingUploader::CommitAllocation(const RingAllocation &alloc) noexcept {
  head_ = alloc.next_head;
  used_ += alloc.consumed;
  unmarked_bytes_ += alloc.consumed;
}

Result<rhi::BufferHandle> StagingUploader::AllocateOverflowLocked(std::span<const u8> payload) {
  const u64 byte_count = static_cast<u64>(payload.size());
  rhi::BufferDesc desc{};
  desc.size = byte_count;
  desc.usage = rhi::BufferUsage::TransferSource;
  desc.memory = rhi::MemoryAccess::Upload;
  desc.debug_name = "StagingUploaderOverflow";

  auto buf_res = device_->CreateBuffer(desc);
  if (!buf_res) {
    return std::unexpected(buf_res.error());
  }

  auto map_res = device_->MapBuffer(*buf_res);
  if (!map_res) {
    (void)device_->Destroy(*buf_res);
    return std::unexpected(map_res.error());
  }

  if (map_res->size() < byte_count) {
    (void)device_->Destroy(*buf_res);
    return std::unexpected(Error{
        ErrorCategory::DeviceFailure,
        "StagingUploader::AllocateOverflowLocked: mapped overflow buffer smaller than payload",
    });
  }

  std::memcpy(map_res->data(), payload.data(), static_cast<size_t>(byte_count));
  if (auto flush_res = device_->FlushMappedBuffer(*buf_res, 0u, byte_count); !flush_res) {
    (void)device_->Destroy(*buf_res);
    return std::unexpected(flush_res.error());
  }

  return *buf_res;
}

VoidResult StagingUploader::StageBufferUpload(rhi::CommandEncoder &encoder, rhi::BufferHandle dst,
                                              u64 dst_offset, std::span<const u8> data) {
  if (data.empty()) {
    return {};
  }

  std::scoped_lock lock(mutex_);
  if (device_ == nullptr || !buffer_ || mapped_.empty()) {
    return std::unexpected(Error{
        ErrorCategory::DeviceFailure,
        "StagingUploader::StageBufferUpload: uploader is not initialized",
    });
  }

  if (!dst) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "StagingUploader::StageBufferUpload: destination buffer handle is "
        "invalid",
    });
  }

  const u64 byte_count = static_cast<u64>(data.size());
  RingAllocation alloc{};
  bool fits_ring = TryAllocate(byte_count, kBufferAlignment, alloc);
  if (!fits_ring) {
    ReclaimLocked(*device_);
    fits_ring = TryAllocate(byte_count, kBufferAlignment, alloc);
  }

  if (fits_ring) {
    std::memcpy(mapped_.data() + alloc.offset, data.data(), static_cast<size_t>(byte_count));
    /* Flushed here: the write must be visible before whichever submit carries the copy. */
    MOSAIC_TRY(device_->FlushMappedBuffer(buffer_, alloc.offset, byte_count));

    rhi::BufferCopy copy{};
    copy.source_offset = alloc.offset;
    copy.destination_offset = dst_offset;
    copy.size = byte_count;

    if (auto copy_res = encoder.CopyBuffer(buffer_, dst, copy); !copy_res) {
      return std::unexpected(copy_res.error());
    }

    CommitAllocation(alloc);
    return {};
  }

  /* Single-frame burst exceeded the fixed ring buffer: allocate a transient
   * overflow upload buffer retired automatically once its submission timeline
   * completes. */
  auto overflow_res = AllocateOverflowLocked(data);
  if (!overflow_res) {
    return std::unexpected(overflow_res.error());
  }

  rhi::BufferCopy copy{};
  copy.source_offset = 0u;
  copy.destination_offset = dst_offset;
  copy.size = byte_count;

  if (auto copy_res = encoder.CopyBuffer(*overflow_res, dst, copy); !copy_res) {
    (void)device_->Destroy(*overflow_res);
    return std::unexpected(copy_res.error());
  }

  unmarked_overflow_.push_back(*overflow_res);
  return {};
}

VoidResult StagingUploader::StageTextureUploadLocked(rhi::CommandEncoder &encoder,
                                                     rhi::TextureHandle dst, u32 x, u32 y,
                                                     u32 width, u32 height, u32 mip,
                                                     u32 array_layer, u64 byte_size,
                                                     std::span<const u8> raw_bytes) {
  if (width == 0u || height == 0u || byte_size == 0u) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "StagingUploader::StageTextureUpload: texture dimensions and byte_size "
        "must be non-zero",
    });
  }

  if (device_ == nullptr || !buffer_ || mapped_.empty()) {
    return std::unexpected(Error{
        ErrorCategory::DeviceFailure,
        "StagingUploader::StageTextureUpload: uploader is not initialized",
    });
  }

  if (!dst) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "StagingUploader::StageTextureUpload: destination texture handle is "
        "invalid",
    });
  }

  if (static_cast<u64>(raw_bytes.size()) < byte_size) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "StagingUploader::StageTextureUpload: raw_bytes span smaller than "
        "byte_size",
    });
  }

  RingAllocation alloc{};
  bool fits_ring = TryAllocate(byte_size, kTextureAlignment, alloc);
  if (!fits_ring) {
    ReclaimLocked(*device_);
    fits_ring = TryAllocate(byte_size, kTextureAlignment, alloc);
  }

  rhi::BufferTextureCopy copy{};
  copy.texture.aspect = rhi::ImageAspect::Color;
  copy.texture.mip = mip;
  copy.texture.layer = array_layer;
  copy.texture.x = x;
  copy.texture.y = y;
  copy.texture.z = 0u;
  copy.texture.width = width;
  copy.texture.height = height;
  copy.texture.depth = 1u;

  if (fits_ring) {
    std::memcpy(mapped_.data() + alloc.offset, raw_bytes.data(), static_cast<size_t>(byte_size));
    /* Flushed here: the write must be visible before whichever submit carries the copy. */
    MOSAIC_TRY(device_->FlushMappedBuffer(buffer_, alloc.offset, byte_size));
    copy.buffer_offset = alloc.offset;

    if (auto copy_res =
            encoder.CopyBufferToTexture(buffer_, dst, rhi::ImageLayout::TransferDestination, copy);
        !copy_res) {
      return std::unexpected(copy_res.error());
    }

    CommitAllocation(alloc);
    return {};
  }

  auto overflow_res = AllocateOverflowLocked(raw_bytes.first(static_cast<size_t>(byte_size)));
  if (!overflow_res) {
    return std::unexpected(overflow_res.error());
  }

  copy.buffer_offset = 0u;
  if (auto copy_res = encoder.CopyBufferToTexture(*overflow_res, dst,
                                                  rhi::ImageLayout::TransferDestination, copy);
      !copy_res) {
    (void)device_->Destroy(*overflow_res);
    return std::unexpected(copy_res.error());
  }

  unmarked_overflow_.push_back(*overflow_res);
  return {};
}

VoidResult StagingUploader::StageTextureUpload(rhi::CommandEncoder &encoder, rhi::TextureHandle dst,
                                               u32 width, u32 height, u32 mip, u32 array_layer,
                                               u64 byte_size, std::span<const u8> raw_bytes) {
  std::scoped_lock lock(mutex_);
  return StageTextureUploadLocked(encoder, dst, 0u, 0u, width, height, mip, array_layer, byte_size,
                                  raw_bytes);
}

VoidResult StagingUploader::StageTextureRegionUpload(rhi::CommandEncoder &encoder,
                                                     rhi::TextureHandle dst, u32 x, u32 y,
                                                     u32 width, u32 height, u32 mip,
                                                     u32 array_layer, u64 byte_size,
                                                     std::span<const u8> raw_bytes) {
  std::scoped_lock lock(mutex_);
  return StageTextureUploadLocked(encoder, dst, x, y, width, height, mip, array_layer, byte_size,
                                  raw_bytes);
}

VoidResult StagingUploader::StageTexture2DUpload(rhi::CommandEncoder &encoder,
                                                 rhi::TextureHandle dst, u32 width, u32 height,
                                                 u32 mip, std::span<const u8> rgba8) {
  if (width == 0u || height == 0u) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "StagingUploader::StageTexture2DUpload: texture dimensions must be "
        "non-zero",
    });
  }

  const u64 byte_count = static_cast<u64>(width) * static_cast<u64>(height) * 4ull;
  if (static_cast<u64>(rgba8.size()) < byte_count) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "StagingUploader::StageTexture2DUpload: RGBA8 span smaller than "
        "width * height * 4",
    });
  }

  std::scoped_lock lock(mutex_);
  return StageTextureUploadLocked(encoder, dst, 0u, 0u, width, height, mip, 0u, byte_count, rgba8);
}

} /* namespace mosaic::gfx */
