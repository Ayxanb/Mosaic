#pragma once

/* Lock-free Chase-Lev work-stealing deque (Lê et al., PPoPP 2013 memory
   orderings). Single owner calls PushBottom/PopBottom; arbitrary thieves call
   StealTop. Buffer elements are std::atomic<T> so speculative thief loads
   before CAS are UB-free. */

#include <array>
#include <atomic>
#include <cstddef>
#include <type_traits>

#include <mosaic/base/defines.hpp>

namespace mosaic::jobsystem::detail {

enum class StealResult : u8 {
  Empty = 0,
  Success,
  Abort,
};

template <typename T, size_t Capacity = 4096> class ChaseLevDeque {
  static_assert((Capacity & (Capacity - 1)) == 0 && Capacity >= 16,
                "ChaseLevDeque capacity must be a power of two >= 16");
  static_assert(std::is_trivially_copyable_v<T> && std::atomic<T>::is_always_lock_free,
                "ChaseLevDeque element type must be lock-free atomic");

public:
  ChaseLevDeque() noexcept = default;
  ChaseLevDeque(const ChaseLevDeque &) = delete;
  ChaseLevDeque &operator=(const ChaseLevDeque &) = delete;

  /* Owner-only: pushes onto the LIFO bottom end. Returns false if full. */
  bool PushBottom(T item) noexcept {
    const i64 b = bottom_.load(std::memory_order_relaxed);
    const i64 t = top_.load(std::memory_order_acquire);
    if (b - t >= static_cast<i64>(Capacity) - 1)
      return false;

    buffer_[static_cast<size_t>(b) & kMask].store(item, std::memory_order_relaxed);
    /* Release store publishes the buffered item to thieves loading bottom_
       with acquire without requiring a separate fence instruction on ARM64. */
    bottom_.store(b + 1, std::memory_order_release);
    return true;
  }

  /* Owner-only: pops newest item from bottom (preserves cache locality). */
  bool PopBottom(T &out) noexcept {
    const i64 b_cur = bottom_.load(std::memory_order_relaxed);
    /* Fast empty check: top_ only advances monotonically under thieves, so if
       b_cur <= top_ is already observed, the deque is empty and we avoid a
       needless store + seq_cst fence + restore on empty priority lanes. */
    if (b_cur <= top_.load(std::memory_order_relaxed))
      return false;

    const i64 b = b_cur - 1;
    bottom_.store(b, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_seq_cst);
    i64 t = top_.load(std::memory_order_relaxed);

    if (t <= b) {
      const T item = buffer_[static_cast<size_t>(b) & kMask].load(std::memory_order_relaxed);
      if (t == b) {
        /* Last element races with thieves on top_; resolve with seq_cst CAS. */
        if (!top_.compare_exchange_strong(t, t + 1, std::memory_order_seq_cst,
                                          std::memory_order_relaxed)) {
          bottom_.store(b + 1, std::memory_order_relaxed);
          return false;
        }
        bottom_.store(b + 1, std::memory_order_relaxed);
      }
      out = item;
      return true;
    }

    bottom_.store(b + 1, std::memory_order_relaxed);
    return false;
  }

  /* Multi-thief safe: steals oldest item from top (splits largest subtrees). */
  StealResult StealTop(T &out) noexcept {
    i64 t = top_.load(std::memory_order_acquire);
    /* Relaxed empty pre-check avoids issuing a seq_cst fence when polling
       empty victim deques. */
    if (t >= bottom_.load(std::memory_order_relaxed))
      return StealResult::Empty;
    std::atomic_thread_fence(std::memory_order_seq_cst);
    const i64 b = bottom_.load(std::memory_order_acquire);
    if (t < b) {
      const T item = buffer_[static_cast<size_t>(t) & kMask].load(std::memory_order_relaxed);
      if (!top_.compare_exchange_strong(t, t + 1, std::memory_order_seq_cst,
                                        std::memory_order_relaxed)) {
        return StealResult::Abort;
      }
      out = item;
      return StealResult::Success;
    }
    return StealResult::Empty;
  }

  bool Empty() const noexcept {
    const i64 t = top_.load(std::memory_order_acquire);
    const i64 b = bottom_.load(std::memory_order_acquire);
    return t >= b;
  }

  void Reset() noexcept {
    top_.store(0, std::memory_order_relaxed);
    bottom_.store(0, std::memory_order_relaxed);
  }

private:
  static constexpr size_t kMask = Capacity - 1;

  alignas(64) std::atomic<i64> top_{0};
  alignas(64) std::atomic<i64> bottom_{0};
  alignas(64) std::array<std::atomic<T>, Capacity> buffer_{};
};

} /* namespace mosaic::jobsystem::detail */
