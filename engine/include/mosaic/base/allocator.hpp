#pragma once

#include <array>
#include <atomic>
#include <cstddef>

#include <mosaic/base/defines.hpp>

namespace mosaic {

/// Subsystem an allocation is accounted to.
enum class AllocTag : u8 {
  General = 0,
  App,
  Schedule,
  Assets,
  Scene,
  FrameGraph,
  Rhi,
  Physics,
  Audio,
  Scratch,
  Count
};

/// Byte counts are the sizes requested, without alignment overhead.
struct AllocStats {
  u64 live_bytes = 0;
  u64 peak_bytes = 0;
  u64 total_allocs = 0;
  u64 total_frees = 0;
};

class Allocator {
public:
  virtual ~Allocator() = default;
  /// Returns nullptr on failure or for zero bytes; never throws.
  [[nodiscard]] virtual void *Allocate(std::size_t bytes, std::size_t align, AllocTag tag) = 0;
  /// `bytes` and `tag` must match the allocation.
  virtual void Deallocate(void *ptr, std::size_t bytes, AllocTag tag) noexcept = 0;
  [[nodiscard]] virtual AllocStats Stats() const noexcept = 0;
};

/// While alive, counts allocations made through TaggedHeapAllocator on this thread; it does not see
/// operator new or malloc. With `fail_fast`, such an allocation aborts. Nests.
class ScopedNoAllocGuard {
public:
  MOSAIC_CORE_API explicit ScopedNoAllocGuard(bool fail_fast = false) noexcept;
  MOSAIC_CORE_API ~ScopedNoAllocGuard() noexcept;

  ScopedNoAllocGuard(const ScopedNoAllocGuard &) = delete;
  ScopedNoAllocGuard &operator=(const ScopedNoAllocGuard &) = delete;

  [[nodiscard]] MOSAIC_CORE_API static bool IsActive() noexcept;
  /// Calling thread's count since the last reset.
  [[nodiscard]] MOSAIC_CORE_API static u64 ViolationCount() noexcept;
  MOSAIC_CORE_API static void ResetViolations() noexcept;

private:
  bool prev_fail_fast_ = false;
};

/// Thread-safe aligned heap allocator with total and per-tag live-byte counters. An alignment that
/// is not a power of two is rounded up to one. Destruction frees nothing; check HasZeroLeaks for
/// leaks.
class MOSAIC_CORE_API TaggedHeapAllocator final : public Allocator {
public:
  TaggedHeapAllocator() = default;
  ~TaggedHeapAllocator() override = default;

  TaggedHeapAllocator(const TaggedHeapAllocator &) = delete;
  TaggedHeapAllocator &operator=(const TaggedHeapAllocator &) = delete;
  TaggedHeapAllocator(TaggedHeapAllocator &&) = delete;
  TaggedHeapAllocator &operator=(TaggedHeapAllocator &&) = delete;

  [[nodiscard]] void *Allocate(std::size_t bytes, std::size_t align, AllocTag tag) override;
  void Deallocate(void *ptr, std::size_t bytes, AllocTag tag) noexcept override;
  [[nodiscard]] AllocStats Stats() const noexcept override;
  [[nodiscard]] u64 LiveBytesForTag(AllocTag tag) const noexcept;
  [[nodiscard]] bool HasZeroLeaks() const noexcept {
    return live_bytes_.load(std::memory_order_relaxed) == 0u;
  }

private:
  std::atomic<u64> live_bytes_{0u};
  std::atomic<u64> peak_bytes_{0u};
  std::atomic<u64> total_allocs_{0u};
  std::atomic<u64> total_frees_{0u};
  std::array<std::atomic<u64>, static_cast<std::size_t>(AllocTag::Count)> tag_live_bytes_{};
};

} // namespace mosaic
