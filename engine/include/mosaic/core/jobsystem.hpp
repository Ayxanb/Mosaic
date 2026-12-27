#pragma once

// Lock-free priority-laned Chase-Lev work-stealing job system with Counter
// synchronization, main-thread pinned queue, and ParallelFor/ParallelForRange/
// ParallelInvoke helpers.

#include <atomic>
#include <tuple>
#include <type_traits>
#include <utility>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/inplace_function.hpp>

namespace mosaic::jobsystem {
namespace detail {
struct Job;
void Execute(Job &);
} // namespace detail

enum class Priority : u8 {
  High = 0,       // Frame-critical work (physics, culling, render extraction)
  Normal = 1,     // Gameplay & default simulation tasks
  Background = 2, // Asset decode, streaming I/O, low-priority background work
  Count = 3,
};

/// Position of one invocation: group number, index within the group and the executing thread's
/// worker index.
struct JobArgs {
  u32 group_id = 0;
  u32 group_index = 0;
  u32 worker_thread = 0;
  bool is_first_in_grp = false;
  bool is_last_in_grp = false;
};

/// Callables are stored inline (72 bytes) and must not throw.
using JobFn = mosaic::InplaceFunction<void(const JobArgs &), 72>;
using MainJobFn = mosaic::InplaceFunction<void(), 72>;

struct JobSystemStats {
  u64 pop_own_successes = 0;
  u64 steal_attempts = 0;
  u64 steal_aborts = 0;
  u64 steal_successes = 0;
  u64 overflow_pushes = 0;
};

/// Tracks the jobs submitted through it. The destructor waits for them.
struct Counter {
  Counter() = default;
  MOSAIC_CORE_API ~Counter() noexcept;
  Counter(const Counter &) = delete;
  Counter &operator=(const Counter &) = delete;

  [[nodiscard]] MOSAIC_INLINE u64 PendingCount() const noexcept {
    return pending.load(std::memory_order_acquire);
  }
  [[nodiscard]] MOSAIC_INLINE bool IsBusy() const noexcept { return PendingCount() != 0; }

  /// Queues one job. Without a running job system it runs inline before returning.
  MOSAIC_CORE_API void Submit(JobFn fn, Priority priority = Priority::Normal);
  /// Calls `fn` once per index in [0, work_count), one job per `group_size` indices; `fn` must be
  /// copyable. A group_size of 0 means 1.
  MOSAIC_CORE_API void Dispatch(u32 work_count, u32 group_size, JobFn fn,
                                Priority priority = Priority::Normal);
  /// Blocks until the count reaches zero, running other queued jobs meanwhile on workers and the
  /// main thread, so waiting inside a job does not deadlock.
  MOSAIC_CORE_API void Wait();

private:
  friend void detail::Execute(detail::Job &);
  friend void Shutdown();
  void WaitInternal(bool in_shutdown);
  MOSAIC_CORE_API bool FinishJob() noexcept;
  std::atomic<u64> pending{0};
};

/// Starts `worker_count` threads, hardware concurrency minus one (at least one) for 0. The calling
/// thread becomes the main thread. A second call does nothing.
MOSAIC_CORE_API bool Initialize(u32 worker_count = 0);
/// Waits for DetachedCounter, runs every job still queued, stops the workers and drains the
/// main-thread queue. No counter is left busy.
MOSAIC_CORE_API void Shutdown();
MOSAIC_CORE_API u32 GetWorkerCount();
/// Counter for fire-and-forget jobs, waited on by Shutdown.
MOSAIC_CORE_API Counter &DetachedCounter() noexcept;
/// 0..GetWorkerCount()-1 for workers, GetWorkerCount() for the main thread, U32_MAX otherwise.
MOSAIC_CORE_API u32 GetCurrentWorkerIndex();
MOSAIC_CORE_API bool IsMainThread() noexcept;
/// Executes at most one queued job from the local deque or steals from another worker. Returns true
/// if a job was executed. Safe on worker and main threads.
MOSAIC_CORE_API bool HelpExecuteOne() noexcept;

/// Enqueues a callback to run on the main thread during DrainMainThread().
MOSAIC_CORE_API void SubmitMainThread(MainJobFn fn);
/// Runs the callbacks queued so far, in order, on the calling thread and returns how many; ones
/// queued while draining wait for the next call.
MOSAIC_CORE_API u32 DrainMainThread();

MOSAIC_CORE_API JobSystemStats GetStats() noexcept;
MOSAIC_CORE_API void DumpStats();

/// Calls fn(i) for each i in [begin, end) and returns when all are done. A group_size of 0 means 1,
/// as in Counter::Dispatch.
template <typename Fn>
MOSAIC_INLINE void ParallelFor(u32 begin, u32 end, u32 group_size, Fn &&fn,
                               Priority priority = Priority::Normal) {
  if (end <= begin)
    return;
  group_size = group_size > 0u ? group_size : 1u;
  Counter ctr = {};
  ctr.Dispatch(
      end - begin, group_size,
      [begin, group_size, f = std::forward<Fn>(fn)](const JobArgs &a) mutable {
        f(begin + a.group_id * group_size + a.group_index);
      },
      priority);
  ctr.Wait();
}

/// Range-based parallel-for: invokes fn(range_begin, range_end) once per chunk instead of per
/// element, eliminating indirect call overhead on inner loops.
template <typename Fn>
MOSAIC_INLINE void ParallelForRange(u32 count, u32 min_grain, Fn &&fn,
                                    Priority priority = Priority::Normal) {
  if (count == 0u)
    return;
  const u32 grain = (min_grain > 0u) ? min_grain : 1u;
  if (count <= grain) {
    fn(0u, count);
    return;
  }
  const u64 count64 = static_cast<u64>(count);
  const u64 grain64 = static_cast<u64>(grain);
  const u32 chunk_count = static_cast<u32>(count64 / grain64 + (count64 % grain64 != 0u ? 1u : 0u));
  auto &callable = fn;
  Counter ctr = {};
  ctr.Dispatch(
      chunk_count, 1u,
      [count, grain, &callable](const JobArgs &a) {
        const u64 start64 = static_cast<u64>(a.group_id) * static_cast<u64>(grain);
        if (start64 >= static_cast<u64>(count))
          return;
        const u64 end64 = start64 + static_cast<u64>(grain);
        const u32 range_begin = static_cast<u32>(start64);
        const u32 range_end = (end64 < static_cast<u64>(count)) ? static_cast<u32>(end64) : count;
        callable(range_begin, range_end);
      },
      priority);
  ctr.Wait();
}

template <typename Last> MOSAIC_INLINE void ParallelInvoke(Last &&last) {
  std::forward<Last>(last)();
}

namespace detail {
template <typename Tuple, std::size_t... Is>
MOSAIC_INLINE void SubmitParallelInvokePrefix(Counter &ctr, Tuple &tup,
                                              std::index_sequence<Is...>) {
  (ctr.Submit([f = std::get<Is>(tup)](const JobArgs &) mutable { f(); }), ...);
}
} // namespace detail

template <typename... Fns>
MOSAIC_INLINE void ParallelInvoke(Fns &&...fns)
  requires(sizeof...(Fns) >= 2)
{
  constexpr u64 N = sizeof...(Fns);
  auto tup = std::forward_as_tuple(std::forward<Fns>(fns)...);
  Counter ctr = {};
  detail::SubmitParallelInvokePrefix(ctr, tup, std::make_index_sequence<N - 1>{});
  std::get<N - 1>(tup)();
  ctr.Wait();
}

} // namespace mosaic::jobsystem
