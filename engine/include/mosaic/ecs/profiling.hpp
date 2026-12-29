#pragma once

// Worker-local profiling: the scheduler and the parallel-query
// runtime share one opt-in gate (MOSAIC_PROFILE_SYSTEMS) and a thread-local
// node accumulator. Workers never write shared profile state - a data-parallel
// query's chunk jobs record into per-worker slots owned by the query call, and
// the owning thread aggregates the sum after worker execution. Zero cost while
// the gate is off: the disabled path never touches the session or the clock.

#include <atomic>
#include <bit>
#include <mosaic/base/defines.hpp>

namespace mosaic::ecs {
namespace detail {

/// True when MOSAIC_PROFILE_SYSTEMS is set; read once at load.
MOSAIC_ECS_API bool SystemProfilingEnabled() noexcept;

/// Where ForEachParallel on this thread adds its worker-chunk milliseconds; null while no system is
/// executing here.
MOSAIC_ECS_API f64 *CurrentNodeParallelAccum() noexcept;
MOSAIC_ECS_API void SetCurrentNodeParallelAccum(f64 *accum) noexcept;

/// Inline threshold and chunk size of parallel queries, overridable with MOSAIC_QUERY_PARALLEL_MIN
/// and MOSAIC_QUERY_CHUNK_ENTITIES.
MOSAIC_ECS_API u64 ParallelQueryMinEntities() noexcept;
MOSAIC_ECS_API u32 ParallelQueryChunkEntities() noexcept;
MOSAIC_ECS_API u64 ParsePositiveU64(const char *value, u64 fallback) noexcept;
MOSAIC_ECS_API u32 ClampQueryChunkEntities(u64 value) noexcept;

/// Per-call timing slots, one per worker, so chunk jobs need no atomics. Lives on the caller's
/// stack until the jobs finish.
struct QueryProfileSession {
  static constexpr u32 kSlots = 64;
  struct alignas(64) Slot {
    f64 ms = 0.0;
  };
  Slot slots[kSlots] = {};
  alignas(64) std::atomic<u64> overflow_bits{0u};

  void Add(u32 worker, f64 ms) noexcept {
    if (worker < kSlots) {
      slots[worker].ms += ms;
      return;
    }
    u64 cur = overflow_bits.load(std::memory_order_relaxed);
    while (!overflow_bits.compare_exchange_weak(
        cur, std::bit_cast<u64>(std::bit_cast<f64>(cur) + ms), std::memory_order_relaxed,
        std::memory_order_relaxed)) {
    }
  }
  [[nodiscard]] f64 Sum() const noexcept {
    f64 total = std::bit_cast<f64>(overflow_bits.load(std::memory_order_relaxed));
    for (const Slot &s : slots)
      total += s.ms;
    return total;
  }
};

} // namespace detail
} // namespace mosaic::ecs
