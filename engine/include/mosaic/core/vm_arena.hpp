#pragma once

// Virtual-memory linear bump arena: reserves address space up front with zero
// physical RAM cost and commits physical pages lazily in page-aligned granules.

#include <atomic>
#include <cstddef>
#include <mutex>

#include <mosaic/base/defines.hpp>

namespace mosaic::core {

/// Bump arena that reserves address space up front and commits pages as they are used. Alloc is for
/// a single thread; only AllocConcurrent may be called from several. Init, Release, Reset and moves
/// must not overlap allocations.
class MOSAIC_CORE_API VmLinearArena {
public:
  static constexpr u64 kDefaultCommitGranule = 64u * 1024u;

  VmLinearArena() noexcept = default;
  explicit VmLinearArena(u64 capacity_bytes, u64 commit_granule = kDefaultCommitGranule,
                         bool guard_page = false) noexcept;
  ~VmLinearArena();

  VmLinearArena(const VmLinearArena &) = delete;
  VmLinearArena &operator=(const VmLinearArena &) = delete;
  VmLinearArena(VmLinearArena &&other) noexcept;
  VmLinearArena &operator=(VmLinearArena &&other) noexcept;

  /// Reserves a new range, releasing the old one only on success. The capacity is rounded up to
  /// whole pages.
  bool Init(u64 capacity_bytes, u64 commit_granule = kDefaultCommitGranule,
            bool guard_page = false) noexcept;
  void Release() noexcept;

  /// Single-thread fast bump allocation (no atomics on the hot path).
  void *Alloc(u64 bytes, u64 align = alignof(std::max_align_t)) noexcept;

  /// Lock-free bump allocation that locks only to commit a new granule. Returns nullptr when full
  /// or when committing fails.
  void *AllocConcurrent(u64 bytes, u64 align = alignof(std::max_align_t)) noexcept;

  /// Rewinds bump offset to 0. Pass decommit=true to return committed pages to the OS.
  void Reset(bool decommit = false) noexcept;

  bool IsValid() const noexcept { return base_ != nullptr; }
  u64 UsedBytes() const noexcept { return offset_.load(std::memory_order_acquire); }
  u64 CommittedBytes() const noexcept { return committed_.load(std::memory_order_acquire); }
  u64 CapacityBytes() const noexcept { return capacity_; }
  u64 ReservedBytes() const noexcept { return reserved_; }

private:
  bool EnsureCommitted(u64 required_bytes) noexcept;

  u8 *base_ = nullptr;
  u64 capacity_ = 0;
  u64 reserved_ = 0;
  u64 commit_granule_ = kDefaultCommitGranule;
  alignas(64) std::atomic<u64> offset_{0};
  alignas(64) std::atomic<u64> committed_{0};
  std::mutex commit_mutex_;
};

} // namespace mosaic::core
