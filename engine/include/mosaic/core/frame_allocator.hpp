#pragma once

// Per-frame scratch allocators backed by lazy-commit virtual memory arenas
// (zero physical RAM committed until touched). Each App owns one instance.
// Never hold pointers across BeginFrame.

#include <cstddef>
#include <limits>
#include <memory>
#include <new>
#include <span>
#include <type_traits>

#include <mosaic/base/defines.hpp>

namespace mosaic {

struct FrameAllocatorState;

/// Double-buffered bump allocator over lazily committed virtual memory, one per App. Memory from
/// frame N stays valid until BeginFrame is called with the next index of the same parity; do not
/// keep pointers longer. Nothing is destroyed. Alloc is thread-safe; BeginFrame must not run
/// concurrently with it.
struct MOSAIC_CORE_API FrameAllocator {
  static constexpr u64 ARENA_BYTES = 4u * 1024u * 1024u;
  static constexpr u32 ARENA_FRAMES = 2u;

  FrameAllocator();
  explicit FrameAllocator(u64 arena_bytes);
  ~FrameAllocator() noexcept;

  FrameAllocator(const FrameAllocator &) = delete;
  FrameAllocator &operator=(const FrameAllocator &) = delete;
  FrameAllocator(FrameAllocator &&) noexcept;
  FrameAllocator &operator=(FrameAllocator &&) noexcept;

  /// Switches to and rewinds the buffer for `frame_index`.
  void BeginFrame(u64 frame_index);
  /// Returns nullptr for zero bytes, a bad alignment or a full arena.
  void *Alloc(u64 bytes, u64 align) noexcept;
  /// Empty on failure. Elements are default-initialized.
  template <typename T> std::span<T> AllocSpan(u64 count) noexcept {
    static_assert(std::is_trivially_default_constructible_v<T> &&
                      std::is_trivially_destructible_v<T>,
                  "FrameAllocator only stores trivially destructible types");
    if (count == 0)
      return {};
    if (count > std::numeric_limits<size_t>::max() / sizeof(T))
      return {};
    void *p = Alloc(count * sizeof(T), alignof(T));
    return p ? std::span<T>(::new (p) T[count], static_cast<size_t>(count)) : std::span<T>{};
  }
  /// Largest use of one buffer, sampled when BeginFrame rewinds it.
  u64 HighWaterBytes() const noexcept;
  /// True if an allocation failed in the current buffer.
  bool Overflowed() const noexcept;

private:
  std::unique_ptr<FrameAllocatorState> state_;
};

/// Per-thread frame scratch for job system threads, using atomic slot synchronization so
/// allocations never race with frame-boundary resets or teardown. Memory follows the same lifetime
/// as FrameAllocator memory.
struct MOSAIC_CORE_API WorkerFrameArena {
  static constexpr u64 ARENA_BYTES = 256u * 1024u;
  static constexpr u32 ARENA_FRAMES = FrameAllocator::ARENA_FRAMES;
  static constexpr u32 kMaxWorkers = 64;

  /// The calling thread's arena: non-null for job workers and for the thread that initialized the
  /// job system, nullptr elsewhere and past kMaxWorkers.
  static WorkerFrameArena *Get() noexcept;

  void *Alloc(u64 bytes, u64 align) noexcept;
  template <typename T> std::span<T> AllocSpan(u64 count) noexcept {
    static_assert(std::is_trivially_default_constructible_v<T> &&
                      std::is_trivially_destructible_v<T>,
                  "WorkerFrameArena only stores trivially destructible types");
    if (count == 0)
      return {};
    if (count > std::numeric_limits<size_t>::max() / sizeof(T))
      return {};
    void *p = Alloc(count * sizeof(T), alignof(T));
    return p ? std::span<T>(::new (p) T[count], static_cast<size_t>(count)) : std::span<T>{};
  }

  /// Committed physical bytes currently held across this worker's double-buffered arenas.
  [[nodiscard]] u64 CommittedBytes() const noexcept;
  /// Monotonic generation incremented each time this worker slot is reset or torn down.
  [[nodiscard]] u64 FrameGeneration() const noexcept;

private:
  friend MOSAIC_CORE_API void ResetWorkerFrameArenas(u64 frame_index) noexcept;
  friend MOSAIC_CORE_API void ShutdownWorkerFrameArenas() noexcept;
  friend MOSAIC_CORE_API u64 WorkerFrameArenaCommittedBytes() noexcept;
  friend struct WorkerArenaPool;
  u32 worker_index_ = 0;
};

/// Rewinds every worker's buffer for `frame_index` after draining in-flight allocations on each
/// slot. Concurrent callers arriving during a reset receive nullptr and fall back cleanly.
MOSAIC_CORE_API void ResetWorkerFrameArenas(u64 frame_index) noexcept;

/// Decommits all worker frame arenas back to the OS via Reset(true) and releases their virtual
/// memory reservations. Safe to call repeatedly; subsequent allocations re-initialize lazily.
MOSAIC_CORE_API void ShutdownWorkerFrameArenas() noexcept;

/// Total committed physical bytes currently held across all worker frame arenas.
[[nodiscard]] MOSAIC_CORE_API u64 WorkerFrameArenaCommittedBytes() noexcept;

/// Function-local array of `count` uninitialized T from the calling worker's frame arena, falling
/// back to the heap elsewhere or when the arena is full, so callers never handle exhaustion.
template <typename T> class FrameScratch {
public:
  explicit FrameScratch(std::size_t count) {
    if (count == 0u)
      return;
    if (WorkerFrameArena *arena = WorkerFrameArena::Get(); arena != nullptr)
      span_ = arena->AllocSpan<T>(count);
    if (span_.empty()) {
      heap_ = std::make_unique_for_overwrite<T[]>(count);
      span_ = {heap_.get(), count};
    }
  }
  FrameScratch(const FrameScratch &) = delete;
  FrameScratch &operator=(const FrameScratch &) = delete;

  [[nodiscard]] std::span<T> Span() const noexcept { return span_; }

private:
  std::span<T> span_;
  std::unique_ptr<T[]> heap_;
};

} // namespace mosaic
