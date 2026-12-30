#include <mosaic/core/jobsystem.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "chase_lev_deque.hpp"
#include <mosaic/core/crash_reporter.hpp>
#include <mosaic/core/frame_allocator.hpp>
#include <mosaic/base/logging.hpp>

#include "core_log.hpp"
#include <mosaic/platform/platform.hpp>
#include <mosaic/platform/thread.hpp>

namespace mosaic::jobsystem {

struct detail::Job {
  JobFn fn;
  Counter *counter = nullptr;
  u32 group_id = 0;
  u64 group_offset = 0;
  u64 group_size = 1;
  u64 group_max = 1;
  Job *next_free = nullptr;
};

using Job = detail::Job;

namespace {

constexpr size_t kLaneCount = static_cast<size_t>(Priority::Count);
constexpr size_t kDequeCapacity = 4096;
constexpr size_t kSlabChunkSize = 256;
constexpr size_t kLocalCacheMax = 64;
constexpr u32 kSpinIterations = 64;

size_t LaneIndex(Priority p) noexcept {
  const auto idx = static_cast<size_t>(p);
  return idx < kLaneCount ? idx : static_cast<size_t>(Priority::Normal);
}

/* Chunked slab pool with a thread-local cache so hot-path job alloc/free
   avoids global heap calls and lock contention. */
class JobSlabPool {
public:
  Job *Acquire(bool use_tl_cache) {
    SyncThreadLocalEpoch();
    if (!use_tl_cache) {
      std::scoped_lock lock(mutex_);
      EnsureGlobalFreeLocked();
      Job *result = global_free_head_;
      global_free_head_ = result->next_free;
      result->next_free = nullptr;
      return result;
    }
    if (Job *j = tl_free_head_) {
      tl_free_head_ = j->next_free;
      --tl_free_count_;
      j->next_free = nullptr;
      return j;
    }
    return AcquireFromGlobal();
  }

  void Release(Job *j, bool use_tl_cache) noexcept {
    if (!j)
      return;
    SyncThreadLocalEpoch();
    j->fn = {};
    j->counter = nullptr;
    if (!use_tl_cache) {
      std::scoped_lock lock(mutex_);
      j->next_free = global_free_head_;
      global_free_head_ = j;
      return;
    }
    if (tl_free_count_ < kLocalCacheMax) {
      j->next_free = tl_free_head_;
      tl_free_head_ = j;
      ++tl_free_count_;
      return;
    }
    ReleaseBatchToGlobal(j);
  }

  void FlushThreadLocal() noexcept {
    SyncThreadLocalEpoch();
    if (!tl_free_head_)
      return;
    std::scoped_lock lock(mutex_);
    Job *tail = tl_free_head_;
    while (tail->next_free)
      tail = tail->next_free;
    tail->next_free = global_free_head_;
    global_free_head_ = tl_free_head_;
    tl_free_head_ = nullptr;
    tl_free_count_ = 0;
  }

  void Clear() noexcept {
    FlushThreadLocal();
    std::scoped_lock lock(mutex_);
    generation_.fetch_add(1, std::memory_order_release);
    global_free_head_ = nullptr;
    chunks_.clear();
  }

private:
  void EnsureGlobalFreeLocked() {
    if (global_free_head_)
      return;
    auto chunk = std::make_unique<Job[]>(kSlabChunkSize);
    for (size_t i = 0; i + 1 < kSlabChunkSize; ++i) {
      chunk[i].next_free = &chunk[i + 1];
    }
    chunk[kSlabChunkSize - 1].next_free = global_free_head_;
    global_free_head_ = &chunk[0];
    chunks_.push_back(std::move(chunk));
  }

  Job *AcquireFromGlobal() {
    std::scoped_lock lock(mutex_);
    EnsureGlobalFreeLocked();

    /* Pull up to half a local cache batch so subsequent acquires are lock-free.
     */
    Job *head = global_free_head_;
    Job *cur = head;
    size_t taken = 1;
    while (taken < kLocalCacheMax / 2 && cur->next_free) {
      cur = cur->next_free;
      ++taken;
    }
    global_free_head_ = cur->next_free;
    cur->next_free = nullptr;

    Job *result = head;
    if (head->next_free) {
      tl_free_head_ = head->next_free;
      tl_free_count_ = taken - 1;
      result->next_free = nullptr;
    }
    return result;
  }

  void ReleaseBatchToGlobal(Job *extra) noexcept {
    std::scoped_lock lock(mutex_);
    extra->next_free = global_free_head_;
    global_free_head_ = extra;
    /* Return half of thread-local cache to rebalance across threads. */
    size_t give = tl_free_count_ / 2;
    while (give > 0 && tl_free_head_) {
      Job *n = tl_free_head_;
      tl_free_head_ = n->next_free;
      --tl_free_count_;
      n->next_free = global_free_head_;
      global_free_head_ = n;
      --give;
    }
  }

  void SyncThreadLocalEpoch() noexcept {
    const u64 gen = generation_.load(std::memory_order_acquire);
    if (tl_pool_gen_ != gen) {
      tl_free_head_ = nullptr;
      tl_free_count_ = 0;
      tl_pool_gen_ = gen;
    }
  }

  std::mutex mutex_;
  std::atomic<u64> generation_{0};
  std::vector<std::unique_ptr<Job[]>> chunks_;
  Job *global_free_head_ = nullptr;

  static thread_local Job *tl_free_head_;
  static thread_local size_t tl_free_count_;
  static thread_local u64 tl_pool_gen_;
};

thread_local Job *JobSlabPool::tl_free_head_ = nullptr;
thread_local size_t JobSlabPool::tl_free_count_ = 0;
thread_local u64 JobSlabPool::tl_pool_gen_ = 0;

struct alignas(64) WorkerQueues {
  std::array<detail::ChaseLevDeque<Job *, kDequeCapacity>, kLaneCount> lanes;
};

struct OverflowLane {
  std::mutex mutex;
  std::deque<Job *> jobs;
  std::atomic<u64> approx_size{0};

  void Push(Job *j) {
    std::scoped_lock lock(mutex);
    jobs.push_back(j);
    approx_size.fetch_add(1, std::memory_order_release);
  }

  Job *Pop() {
    if (approx_size.load(std::memory_order_acquire) == 0)
      return nullptr;
    std::scoped_lock lock(mutex);
    if (jobs.empty())
      return nullptr;
    Job *j = jobs.front();
    jobs.pop_front();
    approx_size.fetch_sub(1, std::memory_order_release);
    return j;
  }

  void Clear() {
    std::scoped_lock lock(mutex);
    jobs.clear();
    approx_size.store(0, std::memory_order_relaxed);
  }
};

struct alignas(64) WorkerStats {
  std::atomic<u64> pop_own_successes{0};
  std::atomic<u64> steal_attempts{0};
  std::atomic<u64> steal_aborts{0};
  std::atomic<u64> steal_successes{0};
  std::atomic<u64> overflow_pushes{0};

  void Reset() noexcept {
    pop_own_successes.store(0u, std::memory_order_relaxed);
    steal_attempts.store(0u, std::memory_order_relaxed);
    steal_aborts.store(0u, std::memory_order_relaxed);
    steal_successes.store(0u, std::memory_order_relaxed);
    overflow_pushes.store(0u, std::memory_order_relaxed);
  }
};

struct State {
  std::unique_ptr<WorkerQueues[]> workers_q;   /* [0..N-1] workers, [N] main thread */
  std::unique_ptr<WorkerStats[]> worker_stats; /* [0..N-1] workers, [N] main thread */
  alignas(64) WorkerStats external_stats;
  std::array<OverflowLane, kLaneCount> overflow;
  std::mutex lifecycle_mutex;
  std::vector<std::thread> workers;
  std::atomic<u32> worker_count{0};
  std::atomic<bool> running{false};
  std::atomic<bool> stop_requested{false};
  std::atomic<bool> shutting_down{false};
  alignas(64) std::atomic<u32> active_callers{0};

  /* Cache-line isolated wakeup gating: active workers keep sleeping_workers at
     0 so NotifyWorkers() skips wake_mutex/wake_cv syscalls completely. */
  alignas(64) std::atomic<u32> sleeping_workers{0};
  alignas(64) std::atomic<u64> wake_epoch{0};
  std::mutex wake_mutex;
  std::condition_variable wake_cv;

  /* Threads blocked in Counter::Wait() park on external_wait_cv so FinishJob()
     and Shutdown() can wake them without burning CPU in yield loops. */
  std::atomic<u32> external_waiters{0};
  std::mutex external_wait_mutex;
  std::condition_variable external_wait_cv;

  std::mutex main_queue_mutex;
  std::deque<MainJobFn> main_queue;

  JobSlabPool pool;
  Counter detached_counter;
};

State g_state;

/* Dekker-ordered teardown gate: pairs with Shutdown()'s shutting_down store so
   concurrent Submit()/Dispatch()/GetStats() callers either bail out to inline
   execution or finish touching pool/queues/stats before Shutdown() frees them.
 */
class ActiveCallerGuard {
public:
  ActiveCallerGuard() noexcept {
    if (!g_state.running.load(std::memory_order_acquire) ||
        g_state.shutting_down.load(std::memory_order_acquire)) {
      return;
    }
    g_state.active_callers.fetch_add(1u, std::memory_order_seq_cst);
    if (!g_state.running.load(std::memory_order_seq_cst) ||
        g_state.shutting_down.load(std::memory_order_seq_cst)) {
      g_state.active_callers.fetch_sub(1u, std::memory_order_seq_cst);
      return;
    }
    engaged_ = true;
  }

  ~ActiveCallerGuard() noexcept {
    if (engaged_) {
      g_state.active_callers.fetch_sub(1u, std::memory_order_acq_rel);
    }
  }

  ActiveCallerGuard(const ActiveCallerGuard &) = delete;
  ActiveCallerGuard &operator=(const ActiveCallerGuard &) = delete;

  [[nodiscard]] bool Engaged() const noexcept { return engaged_; }

private:
  bool engaged_ = false;
};

void WaitForActiveCallersToDrain() noexcept {
  u32 spins = 0u;
  while (g_state.active_callers.load(std::memory_order_seq_cst) != 0u) {
    if (spins < kSpinIterations) {
      platform::CpuRelax();
      ++spins;
    } else {
      std::this_thread::yield();
    }
  }
}

thread_local u32 tl_worker_index = U32_MAX;
thread_local u64 tl_init_epoch = 0u;
thread_local bool tl_is_pool_worker = false;
thread_local WorkerQueues *tl_my_queues = nullptr;
thread_local WorkerStats *tl_my_stats = nullptr;
thread_local u32 tl_rng_state = 0x9E3779B9u;
std::atomic<u64> g_init_epoch{0u};
std::atomic<std::thread::id> g_main_thread_id{};

MOSAIC_INLINE WorkerQueues *CurrentQueues() noexcept {
  if (tl_my_queues && tl_init_epoch == g_init_epoch.load(std::memory_order_acquire))
    return tl_my_queues;
  return nullptr;
}

MOSAIC_INLINE WorkerStats *CurrentStats() noexcept {
  if (tl_my_stats && tl_init_epoch == g_init_epoch.load(std::memory_order_acquire))
    return tl_my_stats;
  return nullptr;
}

MOSAIC_INLINE void IncOwnStat(std::atomic<u64> WorkerStats::*field) noexcept {
  if (WorkerStats *ws = CurrentStats()) {
    auto &c = ws->*field;
    c.store(c.load(std::memory_order_relaxed) + 1u, std::memory_order_relaxed);
  } else {
    (g_state.external_stats.*field).fetch_add(1u, std::memory_order_relaxed);
  }
}

u32 NextVictimOffset(u32 count) noexcept {
  u32 x = tl_rng_state;
  x ^= x << 13;
  x ^= x >> 17;
  x ^= x << 5;
  tl_rng_state = x ? x : 0x9E3779B9u;
  return x % count;
}

void NotifyWorkers(bool all = false) noexcept {
  /* Dekker fence pairs with WorkerLoop's sleeping_workers increment + seq_cst
     fence: either we observe sleeping_workers > 0 and notify wake_cv, or the
     worker observes our published job during its post-increment queue scan. */
  std::atomic_thread_fence(std::memory_order_seq_cst);
  if (g_state.sleeping_workers.load(std::memory_order_seq_cst) == 0u)
    return;
  {
    std::scoped_lock lock(g_state.wake_mutex);
    g_state.wake_epoch.fetch_add(1u, std::memory_order_release);
  }
  if (all)
    g_state.wake_cv.notify_all();
  else
    g_state.wake_cv.notify_one();
}

void EnqueueJob(Job *job, Priority priority) {
  const size_t lane = LaneIndex(priority);
  WorkerQueues *q = CurrentQueues();
  if (q && q->lanes[lane].PushBottom(job)) {
    NotifyWorkers(false);
    return;
  }
  g_state.overflow[lane].Push(job);
  IncOwnStat(&WorkerStats::overflow_pushes);
  NotifyWorkers(false);
}

/* Both take from the first `lanes` lanes, in order of priority. */
Job *PopLocal(size_t lanes) noexcept {
  WorkerQueues *q = CurrentQueues();
  if (!q)
    return nullptr;
  for (size_t lane = 0; lane < lanes; ++lane) {
    Job *job = nullptr;
    if (q->lanes[lane].PopBottom(job)) {
      IncOwnStat(&WorkerStats::pop_own_successes);
      return job;
    }
  }
  return nullptr;
}

Job *StealOrPull(size_t lanes) noexcept {
  const u32 n = g_state.worker_count.load(std::memory_order_acquire) + 1;
  if (n == 0 || !g_state.workers_q)
    return nullptr;

  /* Priority-ordered drain: always inspect High -> Normal -> Background. */
  for (size_t lane = 0; lane < lanes; ++lane) {
    if (Job *inj = g_state.overflow[lane].Pop()) {
      return inj;
    }

    if (n <= 1)
      continue;
    const u32 self_idx = GetCurrentWorkerIndex();
    const u32 start = NextVictimOffset(n);
    for (u32 i = 0; i < n; ++i) {
      const u32 idx = (start + i) % n;
      if (idx == self_idx)
        continue;
      IncOwnStat(&WorkerStats::steal_attempts);
      Job *job = nullptr;
      const detail::StealResult res = g_state.workers_q[idx].lanes[lane].StealTop(job);
      if (res == detail::StealResult::Success) {
        IncOwnStat(&WorkerStats::steal_successes);
        return job;
      }
      if (res == detail::StealResult::Abort) {
        IncOwnStat(&WorkerStats::steal_aborts);
      }
    }
  }
  return nullptr;
}

void RunPooledJob(Job *job) noexcept {
  detail::Execute(*job);
  g_state.pool.Release(job, CurrentQueues() != nullptr);
}

void WorkerLoop(u32 worker_index) {
  crash::InstallThreadStack();

  char thread_name[16]{};
  std::snprintf(thread_name, sizeof(thread_name), "MosaicWorker-%u", worker_index);
  platform::SetCurrentThreadName(thread_name);
  std::snprintf(thread_name, sizeof(thread_name), "w%02u", worker_index);
  logging::SetCurrentThreadName(thread_name);

  tl_worker_index = worker_index;
  tl_init_epoch = g_init_epoch.load(std::memory_order_acquire);
  tl_is_pool_worker = true;
  tl_my_queues = &g_state.workers_q[worker_index];
  tl_my_stats = &g_state.worker_stats[worker_index];
  tl_rng_state = 0x9E3779B9u ^ (worker_index * 2654435761u + 1u);

  /* A stop request only ends a worker once it finds nothing to run: queued jobs are owed to their
     counters. */
  for (;;) {
    if (Job *job = PopLocal(kLaneCount)) {
      RunPooledJob(job);
      continue;
    }
    if (Job *job = StealOrPull(kLaneCount)) {
      RunPooledJob(job);
      continue;
    }
    if (g_state.stop_requested.load(std::memory_order_acquire))
      break;

    /* Short spin before parking to absorb tight fork-join latency. */
    bool found = false;
    for (u32 spin = 0;
         spin < kSpinIterations && !g_state.stop_requested.load(std::memory_order_acquire);
         ++spin) {
      platform::CpuRelax();
      if (Job *job = StealOrPull(kLaneCount)) {
        RunPooledJob(job);
        found = true;
        break;
      }
    }
    if (found || g_state.stop_requested.load(std::memory_order_acquire))
      continue;

    /* Dekker sleep protocol: snapshot wake_epoch, announce sleeping_workers,
       issue a full seq_cst fence, then perform one final queue/stop check so
       concurrent producers cannot miss our sleep transition. */
    const u64 epoch = g_state.wake_epoch.load(std::memory_order_acquire);
    g_state.sleeping_workers.fetch_add(1u, std::memory_order_acq_rel);
    std::atomic_thread_fence(std::memory_order_seq_cst);

    if (Job *job = StealOrPull(kLaneCount)) {
      g_state.sleeping_workers.fetch_sub(1u, std::memory_order_acq_rel);
      RunPooledJob(job);
      continue;
    }
    {
      std::unique_lock lock(g_state.wake_mutex);
      g_state.wake_cv.wait(lock, [&]() {
        return g_state.wake_epoch.load(std::memory_order_acquire) != epoch ||
               g_state.stop_requested.load(std::memory_order_acquire);
      });
    }
    g_state.sleeping_workers.fetch_sub(1u, std::memory_order_acq_rel);
  }

  g_state.pool.FlushThreadLocal();
  tl_is_pool_worker = false;
  tl_my_stats = nullptr;
  tl_my_queues = nullptr;
  tl_worker_index = U32_MAX;
}

} /* namespace */

void detail::Execute(Job &job) {
  /* Compute bounded iteration count in 64-bit arithmetic so group_offset + i
     and abs + 1 can never wrap around u32 near U32_MAX. */
  const u64 remaining = job.group_offset < job.group_max ? (job.group_max - job.group_offset) : 0u;
  const u64 count = std::min<u64>(job.group_size, remaining);
  const u32 worker_idx = GetCurrentWorkerIndex();
  for (u64 i = 0; i < count; ++i) {
    JobArgs args;
    args.group_id = job.group_id;
    args.group_index = static_cast<u32>(i);
    args.worker_thread = worker_idx;
    args.is_first_in_grp = (i == 0u);
    args.is_last_in_grp = (i + 1u == count);
    job.fn(args);
  }
  job.fn = {};
  if (job.counter)
    job.counter->FinishJob();
}

Counter::~Counter() noexcept { Wait(); }

bool Counter::FinishJob() noexcept {
  if (pending.fetch_sub(1, std::memory_order_seq_cst) != 1)
    return false;
  if (g_state.external_waiters.load(std::memory_order_seq_cst) > 0u) {
    std::scoped_lock wlock(g_state.external_wait_mutex);
    g_state.external_wait_cv.notify_all();
  }
  return true;
}

void Counter::Submit(JobFn fn, Priority priority) {
  if (!fn)
    return;
  if (priority == Priority::Background)
    has_background.store(true, std::memory_order_release);
  pending.fetch_add(1, std::memory_order_acq_rel);

  ActiveCallerGuard caller_guard;
  if (!caller_guard.Engaged() || g_state.worker_count.load(std::memory_order_acquire) == 0u) {
    Job inline_job{};
    inline_job.fn = std::move(fn);
    inline_job.counter = this;
    detail::Execute(inline_job);
    return;
  }

  Job *job = g_state.pool.Acquire(CurrentQueues() != nullptr);
  job->fn = std::move(fn);
  job->counter = this;
  job->group_id = 0;
  job->group_offset = 0;
  job->group_size = 1;
  job->group_max = 1;
  EnqueueJob(job, priority);
}

void Counter::Dispatch(u32 work_count, u32 group_size, JobFn fn, Priority priority) {
  if (!fn || work_count == 0)
    return;
  if (priority == Priority::Background)
    has_background.store(true, std::memory_order_release);
  if (group_size == 0)
    group_size = 1;

  const u64 work_count64 = static_cast<u64>(work_count);
  const u64 group_size64 = static_cast<u64>(group_size);
  const u32 group_count =
      static_cast<u32>(work_count64 / group_size64 + (work_count64 % group_size64 != 0u ? 1u : 0u));

  ActiveCallerGuard caller_guard;
  if (!caller_guard.Engaged() || g_state.worker_count.load(std::memory_order_acquire) == 0u) {
    for (u32 g = 0; g < group_count; ++g) {
      Job inline_job{};
      inline_job.fn = fn;
      inline_job.counter = this;
      inline_job.group_id = g;
      inline_job.group_offset = static_cast<u64>(g) * group_size64;
      inline_job.group_size = group_size64;
      inline_job.group_max = work_count64;
      pending.fetch_add(1, std::memory_order_acq_rel);
      detail::Execute(inline_job);
    }
    return;
  }

  const size_t lane = LaneIndex(priority);
  pending.fetch_add(group_count, std::memory_order_acq_rel);

  const bool use_tl_cache = CurrentQueues() != nullptr;
  for (u32 g = 0; g < group_count; ++g) {
    Job *job = g_state.pool.Acquire(use_tl_cache);
    job->fn = fn;
    job->counter = this;
    job->group_id = g;
    job->group_offset = static_cast<u64>(g) * group_size64;
    job->group_size = group_size64;
    job->group_max = work_count64;

    WorkerQueues *q = CurrentQueues();
    if (!q || !q->lanes[lane].PushBottom(job)) {
      g_state.overflow[lane].Push(job);
      IncOwnStat(&WorkerStats::overflow_pushes);
    }
  }

  NotifyWorkers(group_count > 1);
}

void Counter::Wait() { WaitInternal(false); }

void Counter::WaitInternal(bool in_shutdown) {
  if (!IsBusy())
    return;

  /* Background work may take far longer than a frame, so whoever waits for frame work leaves it to
     the workers. */
  const size_t lanes = in_shutdown || has_background.load(std::memory_order_acquire)
                           ? kLaneCount
                           : LaneIndex(Priority::Background);

  const auto wait_passive = [&](bool timed) {
    g_state.external_waiters.fetch_add(1u, std::memory_order_seq_cst);
    {
      std::unique_lock lock(g_state.external_wait_mutex);
      const auto pred = [&]() {
        return pending.load(std::memory_order_seq_cst) == 0u ||
               (!g_state.running.load(std::memory_order_acquire) &&
                !g_state.shutting_down.load(std::memory_order_acquire));
      };
      if (timed) {
        g_state.external_wait_cv.wait_for(lock, std::chrono::milliseconds(1), pred);
      } else {
        g_state.external_wait_cv.wait(lock, pred);
      }
    }
    g_state.external_waiters.fetch_sub(1u, std::memory_order_seq_cst);
  };

  /* Pool workers are joined before Shutdown() frees queues/stats/pool, and
     Shutdown() itself calls WaitInternal(true) while holding lifecycle_mutex,
     so both can safely help drain work even after shutting_down is set. */
  if (in_shutdown || tl_is_pool_worker) {
    if (g_state.running.load(std::memory_order_acquire) &&
        g_state.worker_count.load(std::memory_order_acquire) > 0u && CurrentQueues() != nullptr) {
      u32 empty_spins = 0u;
      while (IsBusy() && g_state.running.load(std::memory_order_acquire)) {
        if (Job *job = PopLocal(lanes)) {
          RunPooledJob(job);
          empty_spins = 0u;
          continue;
        }
        if (Job *job = StealOrPull(lanes)) {
          RunPooledJob(job);
          empty_spins = 0u;
          continue;
        }
        if (!IsBusy())
          break;
        if (empty_spins < kSpinIterations) {
          const u32 pauses = 1u << std::min<u32>(empty_spins, 4u);
          for (u32 p = 0u; p < pauses && IsBusy(); ++p) {
            platform::CpuRelax();
          }
          ++empty_spins;
        } else {
          wait_passive(true);
        }
      }
    } else if (g_state.running.load(std::memory_order_acquire) ||
               g_state.shutting_down.load(std::memory_order_acquire)) {
      wait_passive(false);
    }
    return;
  }

  /* Non-worker callers outside Shutdown() must hold ActiveCallerGuard whenever
     touching queues/stats/pool so Shutdown() cannot free them concurrently. */
  u32 empty_spins = 0u;
  while (IsBusy()) {
    bool can_help = false;
    {
      ActiveCallerGuard caller_guard;
      if (caller_guard.Engaged() && g_state.worker_count.load(std::memory_order_acquire) > 0u &&
          CurrentQueues() != nullptr) {
        can_help = true;
        while (IsBusy() && g_state.running.load(std::memory_order_acquire) &&
               !g_state.shutting_down.load(std::memory_order_acquire)) {
          if (Job *job = PopLocal(lanes)) {
            RunPooledJob(job);
            empty_spins = 0u;
            continue;
          }
          if (Job *job = StealOrPull(lanes)) {
            RunPooledJob(job);
            empty_spins = 0u;
            continue;
          }
          if (!IsBusy())
            break;
          if (empty_spins < kSpinIterations) {
            const u32 pauses = 1u << std::min<u32>(empty_spins, 4u);
            for (u32 p = 0u; p < pauses && IsBusy(); ++p) {
              platform::CpuRelax();
            }
            ++empty_spins;
          } else {
            break;
          }
        }
      }
    }

    if (!IsBusy())
      break;
    if (!g_state.running.load(std::memory_order_acquire) &&
        !g_state.shutting_down.load(std::memory_order_acquire)) {
      break;
    }

    wait_passive(can_help && !g_state.shutting_down.load(std::memory_order_acquire));
  }
}

bool Initialize(u32 worker_count) {
  std::scoped_lock lifecycle_lock(g_state.lifecycle_mutex);
  if (g_state.running.load(std::memory_order_acquire))
    return true;

  u32 n = worker_count;
  if (n == 0) {
    const u32 hw = std::thread::hardware_concurrency();
    n = (hw > 1) ? (hw - 1) : 1;
  }

  g_main_thread_id.store(std::this_thread::get_id(), std::memory_order_release);
  g_state.worker_count.store(n, std::memory_order_release);
  g_state.workers_q = std::make_unique<WorkerQueues[]>(n + 1);
  g_state.worker_stats = std::make_unique<WorkerStats[]>(n + 1);
  g_state.external_stats.Reset();
  g_state.sleeping_workers.store(0u, std::memory_order_relaxed);
  g_state.wake_epoch.store(0u, std::memory_order_relaxed);
  for (auto &ov : g_state.overflow)
    ov.Clear();

  tl_worker_index = n;
  tl_init_epoch = g_init_epoch.fetch_add(1u, std::memory_order_acq_rel) + 1u;
  tl_my_queues = &g_state.workers_q[n];
  tl_my_stats = &g_state.worker_stats[n];
  tl_rng_state = 0x9E3779B9u ^ (n * 2654435761u + 1u);

  g_state.stop_requested.store(false, std::memory_order_relaxed);
  g_state.shutting_down.store(false, std::memory_order_relaxed);
  g_state.running.store(true, std::memory_order_release);
  g_state.workers.reserve(n);
  for (u32 i = 0; i < n; ++i) {
    g_state.workers.emplace_back(WorkerLoop, i);
  }

  MOSAIC_LOG_INFO(logcat::LogJobs, "Job system started: {} worker threads, 3 priority lanes", n);
  return true;
}

void Shutdown() {
  std::scoped_lock lifecycle_lock(g_state.lifecycle_mutex);
  if (!g_state.running.load(std::memory_order_acquire))
    return;
  if (g_state.shutting_down.exchange(true, std::memory_order_seq_cst))
    return;

  WaitForActiveCallersToDrain();

  g_state.detached_counter.WaitInternal(true);

  g_state.stop_requested.store(true, std::memory_order_seq_cst);
  {
    std::scoped_lock lock(g_state.wake_mutex);
    g_state.wake_epoch.fetch_add(1u, std::memory_order_release);
  }
  g_state.wake_cv.notify_all();
  for (auto &w : g_state.workers) {
    if (w.joinable())
      w.join();
  }
  g_state.workers.clear();
  ReleaseWorkerFrameArenas();

  /* Publish running = false under external_wait_mutex and wake all external
     threads blocked in Counter::Wait() so shutdown can never hang them. */
  {
    std::scoped_lock wlock(g_state.external_wait_mutex);
    g_state.running.store(false, std::memory_order_release);
  }
  g_state.external_wait_cv.notify_all();

  (void)DrainMainThread();
  WaitForActiveCallersToDrain();

  /* Invalidate stale thread-local queue/stats/index bindings across all threads
     before releasing the backing arrays. */
  g_init_epoch.fetch_add(1u, std::memory_order_acq_rel);

  for (auto &ov : g_state.overflow)
    ov.Clear();
  if (g_state.worker_stats) {
    const u32 slot_count = g_state.worker_count.load(std::memory_order_acquire) + 1u;
    for (u32 i = 0u; i < slot_count; ++i) {
      const WorkerStats &ws = g_state.worker_stats[i];
      g_state.external_stats.pop_own_successes.fetch_add(
          ws.pop_own_successes.load(std::memory_order_relaxed), std::memory_order_relaxed);
      g_state.external_stats.steal_attempts.fetch_add(
          ws.steal_attempts.load(std::memory_order_relaxed), std::memory_order_relaxed);
      g_state.external_stats.steal_aborts.fetch_add(ws.steal_aborts.load(std::memory_order_relaxed),
                                                    std::memory_order_relaxed);
      g_state.external_stats.steal_successes.fetch_add(
          ws.steal_successes.load(std::memory_order_relaxed), std::memory_order_relaxed);
      g_state.external_stats.overflow_pushes.fetch_add(
          ws.overflow_pushes.load(std::memory_order_relaxed), std::memory_order_relaxed);
    }
    g_state.worker_stats.reset();
  }
  g_state.workers_q.reset();
  g_state.worker_count.store(0u, std::memory_order_release);
  g_main_thread_id.store(std::thread::id{}, std::memory_order_release);
  g_state.pool.Clear();

  tl_my_stats = nullptr;
  tl_my_queues = nullptr;
  tl_worker_index = U32_MAX;
  g_state.stop_requested.store(false, std::memory_order_relaxed);
  {
    std::scoped_lock wlock(g_state.external_wait_mutex);
    g_state.shutting_down.store(false, std::memory_order_release);
  }
  g_state.external_wait_cv.notify_all();
}

u32 GetWorkerCount() { return g_state.worker_count.load(std::memory_order_acquire); }
Counter &DetachedCounter() noexcept { return g_state.detached_counter; }
u32 GetCurrentWorkerIndex() {
  if (tl_worker_index != U32_MAX && tl_init_epoch == g_init_epoch.load(std::memory_order_acquire))
    return tl_worker_index;
  return U32_MAX;
}
bool IsMainThread() noexcept {
  return std::this_thread::get_id() == g_main_thread_id.load(std::memory_order_acquire);
}

bool HelpExecuteOne() noexcept {
  ActiveCallerGuard caller_guard;
  if (!caller_guard.Engaged() || g_state.worker_count.load(std::memory_order_acquire) == 0u) {
    return false;
  }
  if (Job *job = PopLocal(kLaneCount)) {
    RunPooledJob(job);
    return true;
  }
  if (Job *job = StealOrPull(kLaneCount)) {
    RunPooledJob(job);
    return true;
  }
  return false;
}

void SubmitMainThread(MainJobFn fn) {
  if (!fn)
    return;
  std::scoped_lock lock(g_state.main_queue_mutex);
  g_state.main_queue.push_back(std::move(fn));
}

u32 DrainMainThread() {
  std::deque<MainJobFn> local;
  {
    std::scoped_lock lock(g_state.main_queue_mutex);
    local.swap(g_state.main_queue);
  }
  u32 executed = 0;
  for (auto &fn : local) {
    if (fn) {
      fn();
      ++executed;
    }
  }
  return executed;
}

JobSystemStats GetStats() noexcept {
  JobSystemStats out{};
  const auto accum = [&](const WorkerStats &ws) noexcept {
    out.pop_own_successes += ws.pop_own_successes.load(std::memory_order_relaxed);
    out.steal_attempts += ws.steal_attempts.load(std::memory_order_relaxed);
    out.steal_aborts += ws.steal_aborts.load(std::memory_order_relaxed);
    out.steal_successes += ws.steal_successes.load(std::memory_order_relaxed);
    out.overflow_pushes += ws.overflow_pushes.load(std::memory_order_relaxed);
  };
  accum(g_state.external_stats);
  ActiveCallerGuard caller_guard;
  if (caller_guard.Engaged() && g_state.worker_stats) {
    const u32 slot_count = g_state.worker_count.load(std::memory_order_acquire) + 1u;
    for (u32 i = 0u; i < slot_count; ++i) {
      accum(g_state.worker_stats[i]);
    }
  }
  return out;
}

void DumpStats() {
  const JobSystemStats s = GetStats();
  MOSAIC_LOG_INFO(
      logcat::LogJobs, "Job stats: pop_own={} steal_ok={} steal_abort={} steal_try={} overflow={}",
      s.pop_own_successes, s.steal_successes, s.steal_aborts, s.steal_attempts, s.overflow_pushes);
}

} /* namespace mosaic::jobsystem */
