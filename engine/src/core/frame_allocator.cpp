#include <mosaic/core/frame_allocator.hpp>

#include <atomic>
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
              "WorkerSlot::active bool assumes double-buffered arenas");

struct WorkerSlot {
  core::VmLinearArena arenas[WorkerFrameArena::ARENA_FRAMES];
  std::atomic<bool> active{false};
  std::atomic<bool> initialized{false};
};

struct alignas(64) WorkerStorage {
  WorkerSlot slot;
  WorkerFrameArena handle;
};

} /* namespace */

struct WorkerArenaPool {
  WorkerStorage workers[WorkerFrameArena::kMaxWorkers];

  WorkerArenaPool() {
    for (u32 i = 0; i < WorkerFrameArena::kMaxWorkers; ++i) {
      /* Handles carry immutable worker indices; VM reservations stay
         uncommitted until first use. */
      workers[i].handle.worker_index_ = i;
      workers[i].slot.active.store(false, std::memory_order_relaxed);
      workers[i].slot.initialized.store(false, std::memory_order_relaxed);
    }
  }
};

namespace {

WorkerArenaPool &GetWorkerPool() {
  static WorkerArenaPool pool;
  return pool;
}

bool EnsureWorkerSlot(WorkerSlot &slot) noexcept {
  if (slot.initialized.load(std::memory_order_acquire))
    return true;
  for (u32 f = 0; f < WorkerFrameArena::ARENA_FRAMES; ++f) {
    if (!slot.arenas[f].Init(WorkerFrameArena::ARENA_BYTES, 16u * 1024u, true)) {
      for (u32 prev = 0; prev < f; ++prev) {
        slot.arenas[prev].Release();
      }
      return false;
    }
  }
  slot.initialized.store(true, std::memory_order_release);
  return true;
}

} /* namespace */

WorkerFrameArena *WorkerFrameArena::Get() noexcept {
  const u32 wi = jobsystem::GetCurrentWorkerIndex();
  if (wi == U32_MAX || wi >= kMaxWorkers)
    return nullptr;
  return &GetWorkerPool().workers[wi].handle;
}

void *WorkerFrameArena::Alloc(u64 bytes, u64 align) noexcept {
  if (bytes == 0 || worker_index_ >= kMaxWorkers)
    return nullptr;
  WorkerSlot &slot = GetWorkerPool().workers[worker_index_].slot;
  if (!EnsureWorkerSlot(slot))
    return nullptr;
  const u32 idx = slot.active.load(std::memory_order_acquire) ? 1u : 0u;
  return slot.arenas[idx].Alloc(bytes, align);
}

void ResetWorkerFrameArenas(u64 frame_index) noexcept {
  const u32 next = static_cast<u32>(frame_index % WorkerFrameArena::ARENA_FRAMES);
  auto &pool = GetWorkerPool();
  for (u32 i = 0; i < WorkerFrameArena::kMaxWorkers; ++i) {
    WorkerSlot &slot = pool.workers[i].slot;
    if (slot.initialized.load(std::memory_order_acquire) && slot.arenas[next].IsValid()) {
      slot.arenas[next].Reset(false);
    }
    slot.active.store(next != 0u, std::memory_order_release);
  }
}

void ReleaseWorkerFrameArenas() noexcept {
  for (WorkerStorage &worker : GetWorkerPool().workers) {
    if (!worker.slot.initialized.exchange(false, std::memory_order_acq_rel))
      continue;
    for (core::VmLinearArena &arena : worker.slot.arenas)
      arena.Release();
    worker.slot.active.store(false, std::memory_order_release);
  }
}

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
