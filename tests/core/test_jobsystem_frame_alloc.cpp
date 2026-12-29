#include <doctest.h>

#include <mosaic/core/frame_allocator.hpp>
#include <mosaic/core/jobsystem.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <thread>
#include <vector>

using namespace mosaic;

TEST_CASE("Jobsystem: Counter::Submit runs every job before Wait returns") {
  std::atomic<u32> ran{0};
  jobsystem::Counter ctr;
  for (u32 i = 0; i < 64; ++i)
    ctr.Submit([&ran](const jobsystem::JobArgs &) { ran.fetch_add(1, std::memory_order_relaxed); });
  ctr.Wait();
  CHECK(ran.load() == 64);
  CHECK(!ctr.IsBusy());
}

TEST_CASE("Jobsystem: ParallelInvoke runs all branches") {
  std::atomic<u32> mask{0};
  jobsystem::ParallelInvoke([&] { mask.fetch_or(1u); }, [&] { mask.fetch_or(2u); },
                            [&] { mask.fetch_or(4u); });
  CHECK(mask.load() == 7u);
}

TEST_CASE("Jobsystem: ParallelFor visits each index exactly once") {
  constexpr u32 N = 1000;
  std::atomic<u64> sum{0};
  jobsystem::ParallelFor(0u, N, 64u, [&](u32 i) { sum.fetch_add(i, std::memory_order_relaxed); });
  CHECK(sum.load() == static_cast<u64>(N) * (N - 1) / 2);
}

/* Regression guard for the worker-park-predicate bug: dispatched work must
   actually execute on worker threads, not just be drained by the thread that
   calls Wait(). Each job records the worker index it ran on; we then assert at
   least one job ran off the calling thread. The brief per-job sleep stops the
   caller from draining the whole batch before the workers wake, which is what
   exercises real parallelism. */
TEST_CASE("Jobsystem: dispatched work runs on real worker threads") {
  const u32 workers = jobsystem::GetWorkerCount();
  if (workers == 0)
    return; /* single-threaded build: nothing to prove */

  const u32 slots = workers + 1; /* worker indices [0..workers-1] + the caller */
  const u32 caller = jobsystem::GetCurrentWorkerIndex();

  std::vector<std::atomic<u32>> ran(slots);
  for (auto &a : ran)
    a.store(0, std::memory_order_relaxed);

  jobsystem::Counter ctr;
  ctr.Dispatch(512, 1, [&ran, slots](const jobsystem::JobArgs &a) {
    if (a.worker_thread < slots)
      ran[a.worker_thread].fetch_add(1, std::memory_order_relaxed);
    std::this_thread::sleep_for(std::chrono::microseconds(50));
  });
  ctr.Wait();

  u32 total = 0, off_caller = 0, distinct = 0;
  for (u32 i = 0; i < slots; ++i) {
    const u32 c = ran[i].load(std::memory_order_relaxed);
    total += c;
    if (c > 0)
      ++distinct;
    if (i != caller)
      off_caller += c;
  }
  CHECK(total == 512);   /* every job ran exactly once */
  CHECK(distinct >= 2);  /* caller + at least one worker participated */
  CHECK(off_caller > 0); /* proof a worker thread actually executed jobs */
}

TEST_CASE("FrameAllocator: allocations are non-null, aligned, and span-typed") {
  FrameAllocator fa;
  fa.BeginFrame(0);

  void *p = fa.Alloc(64, 64);
  REQUIRE(p != nullptr);
  CHECK(reinterpret_cast<std::uintptr_t>(p) % 64 == 0);

  auto span = fa.AllocSpan<u32>(1024);
  REQUIRE(span.size() == 1024);
  span[0] = 0xDEADBEEFu;
  span[1023] = 0xCAFEBABEu;
  CHECK(span[0] == 0xDEADBEEFu);
  CHECK(span[1023] == 0xCAFEBABEu);

  CHECK(!fa.Overflowed());

  /* Zero-count span is empty, not a failure. */
  CHECK(fa.AllocSpan<u32>(0).empty());
}

TEST_CASE("FrameScratch uses the worker arena and falls back to the heap") {
  const auto fill_and_check = [](std::span<u32> s) {
    for (std::size_t i = 0u; i < s.size(); ++i)
      s[i] = static_cast<u32>(i);
    return s.empty() || (s.front() == 0u && s.back() == s.size() - 1u);
  };
  CHECK(FrameScratch<u32>(0u).Span().empty());

  /* Larger than a whole worker arena: must still deliver every element. */
  const FrameScratch<u32> big(WorkerFrameArena::ARENA_BYTES);
  REQUIRE(big.Span().size() == WorkerFrameArena::ARENA_BYTES);
  CHECK(fill_and_check(big.Span()));

  bool off_worker_ok = false;
  std::thread([&] {
    const FrameScratch<u32> s(128u);
    off_worker_ok =
        WorkerFrameArena::Get() == nullptr && s.Span().size() == 128u && fill_and_check(s.Span());
  }).join();
  CHECK(off_worker_ok);
}

TEST_CASE(
    "WorkerFrameArena: multi-frame allocation and ResetWorkerFrameArenas reclaim across workers") {
  constexpr u64 kFrames = 8u;
  constexpr u32 kJobsPerFrame = 16u;
  constexpr u64 kAllocBytes = 12u * 1024u;
  constexpr u64 kAlign = 64u;

  std::atomic<u32> failures{0u};
  std::atomic<u32> successes{0u};

  /* Across 6 frames, total allocations per worker exceed 2x ARENA_BYTES (512 KB),
     so ResetWorkerFrameArenas must reclaim the inactive buffer at each boundary. */
  for (u64 frame = 0u; frame < kFrames; ++frame) {
    ResetWorkerFrameArenas(frame);

    jobsystem::Counter ctr;
    ctr.Dispatch(kJobsPerFrame, 1u, [&](const jobsystem::JobArgs &a) {
      WorkerFrameArena *arena = WorkerFrameArena::Get();
      if (!arena) {
        failures.fetch_add(1u, std::memory_order_relaxed);
        return;
      }
      void *mem = arena->Alloc(kAllocBytes, kAlign);
      if (!mem || (reinterpret_cast<std::uintptr_t>(mem) % kAlign) != 0u) {
        failures.fetch_add(1u, std::memory_order_relaxed);
        return;
      }
      const u8 pattern = static_cast<u8>((frame * 31u + a.group_id) & 0xFFu);
      std::memset(mem, pattern, kAllocBytes);
      const auto *bytes = static_cast<const u8 *>(mem);
      if (bytes[0] != pattern || bytes[kAllocBytes - 1u] != pattern) {
        failures.fetch_add(1u, std::memory_order_relaxed);
        return;
      }
      successes.fetch_add(1u, std::memory_order_relaxed);
    });
    ctr.Wait();
  }

  CHECK(failures.load() == 0u);
  CHECK(successes.load() == static_cast<u32>(kFrames * kJobsPerFrame));

  /* Verify double-buffered alternation on the main worker slot: frame 0 and
     frame 2 reuse the same base address while frame 1 uses the second buffer. */
  ResetWorkerFrameArenas(0u);
  WorkerFrameArena *main_arena = WorkerFrameArena::Get();
  REQUIRE(main_arena != nullptr);
  void *p0 = main_arena->Alloc(128u * 1024u, 64u);
  REQUIRE(p0 != nullptr);

  ResetWorkerFrameArenas(1u);
  void *p1 = main_arena->Alloc(128u * 1024u, 64u);
  REQUIRE(p1 != nullptr);
  CHECK(p1 != p0);

  ResetWorkerFrameArenas(2u);
  void *p2 = main_arena->Alloc(128u * 1024u, 64u);
  REQUIRE(p2 != nullptr);
  CHECK(p2 == p0);
}

TEST_CASE("Shutting the job system down releases the worker arenas") {
  const u32 workers = jobsystem::GetWorkerCount();
  REQUIRE(WorkerFrameArena::Get() != nullptr);
  REQUIRE(WorkerFrameArena::Get()->Alloc(100u, 4u) != nullptr);

  jobsystem::Shutdown();
  CHECK(WorkerFrameArena::Get() == nullptr);
  jobsystem::Initialize(workers);
  REQUIRE(jobsystem::GetWorkerCount() == workers);

  /* A released arena is reserved again, so its first allocation starts a page. */
  REQUIRE(WorkerFrameArena::Get() != nullptr);
  const void *first = WorkerFrameArena::Get()->Alloc(4u, 4u);
  REQUIRE(first != nullptr);
  CHECK(reinterpret_cast<std::uintptr_t>(first) % 4096u == 0u);
}
