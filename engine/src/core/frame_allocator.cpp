#include <mosaic/core/frame_allocator.hpp>

#include <atomic>
#include <mutex>
#include <thread>
#include <utility>

#include <mosaic/core/jobsystem.hpp>
#include <mosaic/core/vm_arena.hpp>

namespace mosaic {

struct alignas(64) FrameAllocatorState {
  core::VmLinearArena arenas[FrameAllocator::ARENA_FRAMES];
  alignas(64) std::atomic<bool> overflowed[FrameAllocator::ARENA_FRAMES]{};
  alignas(64) std::atomic<u32> active_index{0};
  alignas(64) std::atomic<u64> high_water{0};

  explicit FrameAllocatorState(u64 arena_bytes) {
    const u64 cap = (arena_bytes > 0u) ? arena_bytes : FrameAllocator::ARENA_BYTES;
    for (u32 f = 0; f < FrameAllocator::ARENA_FRAMES; ++f) {
      if (!arenas[f].Init(cap, 64u * 1024u, true))
        overflowed[f].store(true, std::memory_order_relaxed);
    }
  }
};

namespace {

static_assert(WorkerFrameArena::ARENA_FRAMES == 2u,
              "WorkerSlot state bit 0 assumes double-buffered arenas");

/* Packed slot state layout:
 * bit 0:     active double-buffer index (0 or 1)
 * bit 1:     resetting/teardown exclusive gate
 * bits 2..31: in-flight Alloc() count
 * bits 32..63: monotonic frame generation */
constexpr u64 kActiveIndexMask = u64{1u};
constexpr u64 kResettingBit = u64{1u} << 1u;
constexpr u32 kInFlightShift = 2u;
constexpr u32 kInFlightBits = 30u;
constexpr u64 kInFlightOne = u64{1u} << kInFlightShift;
constexpr u64 kInFlightMax = (u64{1u} << kInFlightBits) - 1u;
constexpr u64 kInFlightMask = kInFlightMax << kInFlightShift;
constexpr u32 kGenerationShift = 32u;

struct WorkerSlot {
  core::VmLinearArena arenas[WorkerFrameArena::ARENA_FRAMES];
  alignas(64) std::atomic<u64> state{0u};
  std::atomic<bool> initialized{false};
  std::mutex init_mutex;
};

struct alignas(64) WorkerStorage {
  WorkerSlot slot;
  WorkerFrameArena handle;
};

struct SlotAllocGuard {
  WorkerSlot *slot = nullptr;
  u32 active_index = 0u;

  explicit SlotAllocGuard(WorkerSlot &target) noexcept {
    u64 s = target.state.load(std::memory_order_acquire);
    for (;;) {
      if ((s & kResettingBit) != 0u) {
        return;
      }
      if (((s & kInFlightMask) >> kInFlightShift) >= kInFlightMax) {
        return;
      }
      if (target.state.compare_exchange_weak(s, s + kInFlightOne, std::memory_order_acq_rel,
                                             std::memory_order_acquire)) {
        slot = &target;
        active_index = static_cast<u32>(s & kActiveIndexMask);
        return;
      }
    }
  }

  ~SlotAllocGuard() noexcept {
    if (slot != nullptr) {
      slot->state.fetch_sub(kInFlightOne, std::memory_order_release);
    }
  }

  SlotAllocGuard(const SlotAllocGuard &) = delete;
  SlotAllocGuard &operator=(const SlotAllocGuard &) = delete;

  [[nodiscard]] bool Acquired() const noexcept { return slot != nullptr; }
};

bool EnsureWorkerSlot(WorkerSlot &slot) noexcept {
  if (slot.initialized.load(std::memory_order_acquire))
    return true;
  std::scoped_lock lock(slot.init_mutex);
  if (slot.initialized.load(std::memory_order_relaxed))
    return true;
  for (u32 f = 0u; f < WorkerFrameArena::ARENA_FRAMES; ++f) {
    if (!slot.arenas[f].Init(WorkerFrameArena::ARENA_BYTES, 16u * 1024u, true)) {
      for (u32 prev = 0u; prev < f; ++prev) {
        slot.arenas[prev].Release();
      }
      return false;
    }
  }
  slot.initialized.store(true, std::memory_order_release);
  return true;
}

void WaitForInFlightDrain(WorkerSlot &slot) noexcept {
  while ((slot.state.load(std::memory_order_acquire) & kInFlightMask) != 0u) {
    std::this_thread::yield();
  }
}

} /* namespace */

struct WorkerArenaPool {
  WorkerStorage workers[WorkerFrameArena::kMaxWorkers];
  std::mutex reset_mutex;

  WorkerArenaPool() noexcept {
    for (u32 i = 0u; i < WorkerFrameArena::kMaxWorkers; ++i) {
      /* Handles carry immutable worker indices; VM reservations stay
         uninitialized until first use and are released on Shutdown(). */
      workers[i].handle.worker_index_ = i;
      workers[i].slot.state.store(0u, std::memory_order_relaxed);
      workers[i].slot.initialized.store(false, std::memory_order_relaxed);
    }
  }

  ~WorkerArenaPool() noexcept { Shutdown(); }

  void ResetAll(u64 frame_index) noexcept {
    std::scoped_lock lock(reset_mutex);
    const u32 next = static_cast<u32>(frame_index % WorkerFrameArena::ARENA_FRAMES);
    for (u32 i = 0u; i < WorkerFrameArena::kMaxWorkers; ++i) {
      WorkerSlot &slot = workers[i].slot;
      const u64 prev = slot.state.fetch_or(kResettingBit, std::memory_order_acq_rel);
      WaitForInFlightDrain(slot);
      if (slot.initialized.load(std::memory_order_acquire) && slot.arenas[next].IsValid()) {
        slot.arenas[next].Reset(false);
      }
      const u64 next_gen = (prev >> kGenerationShift) + 1u;
      const u64 published = (next_gen << kGenerationShift) | static_cast<u64>(next);
      slot.state.store(published, std::memory_order_release);
    }
  }

  void Shutdown() noexcept {
    std::scoped_lock lock(reset_mutex);
    for (u32 i = 0u; i < WorkerFrameArena::kMaxWorkers; ++i) {
      WorkerSlot &slot = workers[i].slot;
      const u64 prev = slot.state.fetch_or(kResettingBit, std::memory_order_acq_rel);
      WaitForInFlightDrain(slot);
      if (slot.initialized.load(std::memory_order_acquire)) {
        for (u32 f = 0u; f < WorkerFrameArena::ARENA_FRAMES; ++f) {
          if (slot.arenas[f].IsValid()) {
            slot.arenas[f].Reset(true);
            slot.arenas[f].Release();
          }
        }
        slot.initialized.store(false, std::memory_order_release);
      }
      const u64 next_gen = (prev >> kGenerationShift) + 1u;
      slot.state.store(next_gen << kGenerationShift, std::memory_order_release);
    }
  }

  [[nodiscard]] u64 SlotCommittedBytes(u32 index) noexcept {
    if (index >= WorkerFrameArena::kMaxWorkers)
      return 0u;
    std::scoped_lock lock(reset_mutex);
    const WorkerSlot &slot = workers[index].slot;
    if (!slot.initialized.load(std::memory_order_acquire))
      return 0u;
    u64 total = 0u;
    for (u32 f = 0u; f < WorkerFrameArena::ARENA_FRAMES; ++f) {
      total += slot.arenas[f].CommittedBytes();
    }
    return total;
  }

  [[nodiscard]] u64 TotalCommittedBytes() noexcept {
    std::scoped_lock lock(reset_mutex);
    u64 total = 0u;
    for (u32 i = 0u; i < WorkerFrameArena::kMaxWorkers; ++i) {
      const WorkerSlot &slot = workers[i].slot;
      if (!slot.initialized.load(std::memory_order_acquire))
        continue;
      for (u32 f = 0u; f < WorkerFrameArena::ARENA_FRAMES; ++f) {
        total += slot.arenas[f].CommittedBytes();
      }
    }
    return total;
  }
};

namespace {

WorkerArenaPool g_worker_pool;

} /* namespace */

WorkerFrameArena *WorkerFrameArena::Get() noexcept {
  const u32 wi = jobsystem::GetCurrentWorkerIndex();
  if (wi == U32_MAX || wi >= kMaxWorkers)
    return nullptr;
  return &g_worker_pool.workers[wi].handle;
}

void *WorkerFrameArena::Alloc(u64 bytes, u64 align) noexcept {
  if (bytes == 0u || worker_index_ >= kMaxWorkers)
    return nullptr;
  WorkerSlot &slot = g_worker_pool.workers[worker_index_].slot;
  const SlotAllocGuard guard(slot);
  if (!guard.Acquired())
    return nullptr;
  if (!EnsureWorkerSlot(slot))
    return nullptr;
  return slot.arenas[guard.active_index].AllocConcurrent(bytes, align);
}

u64 WorkerFrameArena::CommittedBytes() const noexcept {
  return g_worker_pool.SlotCommittedBytes(worker_index_);
}

u64 WorkerFrameArena::FrameGeneration() const noexcept {
  if (worker_index_ >= kMaxWorkers)
    return 0u;
  return g_worker_pool.workers[worker_index_].slot.state.load(std::memory_order_acquire) >>
         kGenerationShift;
}

void ResetWorkerFrameArenas(u64 frame_index) noexcept { g_worker_pool.ResetAll(frame_index); }

void ShutdownWorkerFrameArenas() noexcept { g_worker_pool.Shutdown(); }

u64 WorkerFrameArenaCommittedBytes() noexcept { return g_worker_pool.TotalCommittedBytes(); }

FrameAllocator::FrameAllocator() : FrameAllocator(ARENA_BYTES) {}

FrameAllocator::FrameAllocator(u64 arena_bytes)
    : state_(std::make_unique<FrameAllocatorState>(arena_bytes)) {}

FrameAllocator::~FrameAllocator() noexcept = default;
FrameAllocator::FrameAllocator(FrameAllocator &&) noexcept = default;
FrameAllocator &FrameAllocator::operator=(FrameAllocator &&) noexcept = default;

void FrameAllocator::BeginFrame(u64 frame_index) {
  if (!state_)
    return;

  FrameAllocatorState &s = *state_;
  const u32 next = static_cast<u32>(frame_index % ARENA_FRAMES);

  core::VmLinearArena &arena = s.arenas[next];
  const u64 used = arena.UsedBytes();
  u64 prev = s.high_water.load(std::memory_order_relaxed);
  while (used > prev &&
         !s.high_water.compare_exchange_weak(prev, used, std::memory_order_relaxed)) {
  }

  /* Reset the target arena and its overflow flag BEFORE publishing the new
     active_index so concurrent Alloc() callers never observe a pre-reset or
     mid-reset arena. */
  if (!arena.IsValid()) {
    s.active_index.store(next, std::memory_order_release);
    return;
  }
  arena.Reset(false);
  s.overflowed[next].store(false, std::memory_order_release);
  s.active_index.store(next, std::memory_order_release);
}

void *FrameAllocator::Alloc(u64 bytes, u64 align) noexcept {
  if (bytes == 0 || !state_)
    return nullptr;
  FrameAllocatorState &s = *state_;
  const u32 idx = s.active_index.load(std::memory_order_acquire);
  if (!s.arenas[idx].IsValid())
    return nullptr;
  void *p = s.arenas[idx].AllocConcurrent(bytes, align);
  if (!p)
    s.overflowed[idx].store(true, std::memory_order_release);
  return p;
}

u64 FrameAllocator::HighWaterBytes() const noexcept {
  return state_ ? state_->high_water.load(std::memory_order_acquire) : 0u;
}

bool FrameAllocator::Overflowed() const noexcept {
  if (!state_)
    return false;
  const FrameAllocatorState &s = *state_;
  return s.overflowed[s.active_index.load(std::memory_order_acquire)].load(
      std::memory_order_acquire);
}

} /* namespace mosaic */
