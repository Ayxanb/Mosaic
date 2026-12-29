#include <mosaic/assets/assets.hpp>
#include <doctest.h>

#include <mosaic/base/allocator.hpp>
#include <mosaic/core/frame_allocator.hpp>
#include <mosaic/core/vm_arena.hpp>
#include <mosaic/platform/virtual_memory.hpp>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <thread>
#include <vector>

using namespace mosaic;

TEST_CASE("OS virtual memory primitives reserve, commit, write, decommit, and "
          "release") {
  const u64 page = platform::vm::PageSize();
  CHECK(page >= 4096);
  CHECK((page & (page - 1)) == 0);

  const u64 reserved = page * 4;
  void *base = platform::vm::Reserve(reserved);
  REQUIRE(base != nullptr);

  REQUIRE(platform::vm::Commit(base, page));
  auto *bytes = static_cast<u8 *>(base);
  bytes[0] = 0xAB;
  bytes[page - 1] = 0xCD;
  CHECK(bytes[0] == 0xAB);
  CHECK(bytes[page - 1] == 0xCD);

  CHECK(platform::vm::Decommit(base, page));
  platform::vm::Release(base, reserved);
}

TEST_CASE("VmLinearArena commits lazily on demand and rewinds cleanly") {
  core::VmLinearArena arena(1024u * 1024u, 64u * 1024u, true);
  REQUIRE(arena.IsValid());
  CHECK(arena.UsedBytes() == 0);
  CHECK(arena.CommittedBytes() == 0);

  void *p1 = arena.Alloc(128, 64);
  REQUIRE(p1 != nullptr);
  CHECK((reinterpret_cast<std::uintptr_t>(p1) % 64) == 0);
  CHECK(arena.CommittedBytes() >= 64u * 1024u);
  CHECK(arena.UsedBytes() >= 128);

  void *p2 = arena.Alloc(256, 256);
  REQUIRE(p2 != nullptr);
  CHECK((reinterpret_cast<std::uintptr_t>(p2) % 256) == 0);

  arena.Reset(false);
  CHECK(arena.UsedBytes() == 0);
  CHECK(arena.CommittedBytes() >= 64u * 1024u);

  arena.Reset(true);
  CHECK(arena.CommittedBytes() == 0);
}

TEST_CASE("VmLinearArena AllocConcurrent is thread-safe across multiple threads") {
  core::VmLinearArena arena(4u * 1024u * 1024u, 64u * 1024u, true);
  REQUIRE(arena.IsValid());

  constexpr int kThreads = 4;
  constexpr int kPer = 500;
  std::atomic<int> ok{0};
  std::vector<std::thread> threads;
  threads.reserve(kThreads);

  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < kPer; ++i) {
        auto *slot = static_cast<u64 *>(arena.AllocConcurrent(sizeof(u64) * 4, 32));
        if (slot && (reinterpret_cast<std::uintptr_t>(slot) % 32) == 0) {
          slot[0] = static_cast<u64>(t * 10000 + i);
          ok.fetch_add(1, std::memory_order_relaxed);
        }
      }
    });
  }
  for (auto &th : threads)
    th.join();

  CHECK(ok.load() == kThreads * kPer);
  CHECK(arena.UsedBytes() >= static_cast<u64>(kThreads * kPer) * sizeof(u64) * 4);
}

TEST_CASE(
    "VmLinearArena preserves offset on failed AllocConcurrent and recommits after Reset(true)") {
  const u64 page = platform::vm::PageSize();
  core::VmLinearArena arena(page * 2u, page, true);
  REQUIRE(arena.IsValid());

  void *first = arena.AllocConcurrent(128u, 64u);
  REQUIRE(first != nullptr);
  const u64 used_after_first = arena.UsedBytes();
  CHECK(used_after_first == 128u);
  CHECK(arena.CommittedBytes() >= page);

  /* Over-capacity concurrent allocation must fail without advancing offset. */
  CHECK(arena.AllocConcurrent(arena.CapacityBytes(), 64u) == nullptr);
  CHECK(arena.UsedBytes() == used_after_first);

  /* Subsequent smaller allocation still fits after the failed request. */
  void *second = arena.AllocConcurrent(128u, 64u);
  REQUIRE(second != nullptr);
  CHECK(arena.UsedBytes() == 256u);

  /* Decommitting reset drops CommittedBytes to 0 and allows clean re-commit. */
  arena.Reset(true);
  CHECK(arena.UsedBytes() == 0u);
  CHECK(arena.CommittedBytes() == 0u);

  void *third = arena.AllocConcurrent(256u, 64u);
  REQUIRE(third != nullptr);
  std::memset(third, 0xA5, 256u);
  CHECK(static_cast<const u8 *>(third)[255] == 0xA5);
  CHECK(arena.CommittedBytes() >= page);
}

TEST_CASE("TaggedHeapAllocator accounts live/peak bytes per tag and detects leaks") {
  mosaic::TaggedHeapAllocator alloc;
  CHECK(alloc.HasZeroLeaks());

  void *a = alloc.Allocate(256u, 64u, mosaic::AllocTag::Assets);
  REQUIRE(a != nullptr);
  CHECK((reinterpret_cast<std::uintptr_t>(a) % 64u) == 0u);
  std::memset(a, 0x5A, 256u);

  CHECK(alloc.Stats().live_bytes == 256u);
  CHECK(alloc.Stats().peak_bytes >= 256u);
  CHECK(alloc.Stats().total_allocs == 1u);
  CHECK(alloc.LiveBytesForTag(mosaic::AllocTag::Assets) == 256u);
  CHECK(alloc.LiveBytesForTag(mosaic::AllocTag::Scene) == 0u);
  CHECK_FALSE(alloc.HasZeroLeaks());

  void *b = alloc.Allocate(512u, 32u, mosaic::AllocTag::Scene);
  REQUIRE(b != nullptr);
  CHECK((reinterpret_cast<std::uintptr_t>(b) % 32u) == 0u);
  CHECK(alloc.Stats().live_bytes == 768u);
  CHECK(alloc.Stats().peak_bytes >= 768u);
  CHECK(alloc.LiveBytesForTag(mosaic::AllocTag::Scene) == 512u);

  alloc.Deallocate(a, 256u, mosaic::AllocTag::Assets);
  CHECK(alloc.LiveBytesForTag(mosaic::AllocTag::Assets) == 0u);
  CHECK(alloc.Stats().live_bytes == 512u);

  alloc.Deallocate(b, 512u, mosaic::AllocTag::Scene);
  CHECK(alloc.LiveBytesForTag(mosaic::AllocTag::Scene) == 0u);
  CHECK(alloc.Stats().live_bytes == 0u);
  CHECK(alloc.Stats().total_frees == 2u);
  CHECK(alloc.HasZeroLeaks());
}

TEST_CASE("ScopedNoAllocGuard records violations when heap allocations occur") {
  mosaic::TaggedHeapAllocator alloc;
  mosaic::ScopedNoAllocGuard::ResetViolations();
  CHECK_FALSE(mosaic::ScopedNoAllocGuard::IsActive());

  {
    mosaic::ScopedNoAllocGuard guard(false);
    CHECK(mosaic::ScopedNoAllocGuard::IsActive());
    void *p = alloc.Allocate(64u, 16u, mosaic::AllocTag::Scratch);
    REQUIRE(p != nullptr);
    CHECK(mosaic::ScopedNoAllocGuard::ViolationCount() >= 1u);
    alloc.Deallocate(p, 64u, mosaic::AllocTag::Scratch);
  }

  CHECK_FALSE(mosaic::ScopedNoAllocGuard::IsActive());
  CHECK(alloc.HasZeroLeaks());
}

TEST_CASE("FrameAllocator allocates aligned spans and resets cleanly on BeginFrame") {
  FrameAllocator fa;
  fa.BeginFrame(0u);
  CHECK_FALSE(fa.Overflowed());

  auto span = fa.AllocSpan<u64>(64u);
  REQUIRE(span.size() == 64u);
  CHECK((reinterpret_cast<std::uintptr_t>(span.data()) % alignof(u64)) == 0u);
  for (u64 i = 0; i < 64u; ++i)
    span[static_cast<std::size_t>(i)] = i * 7u;
  CHECK(span[63] == 63u * 7u);

  fa.BeginFrame(1u);
  CHECK_FALSE(fa.Overflowed());
  fa.BeginFrame(2u);
  CHECK_FALSE(fa.Overflowed());
  CHECK(fa.HighWaterBytes() >= 64u * sizeof(u64));
}

TEST_CASE("TaggedHeapAllocator handles over-aligned types, rounding, and multi-tag peaks") {
  mosaic::TaggedHeapAllocator alloc;
  CHECK(alloc.HasZeroLeaks());

  /* Zero-byte and unrepresentable-alignment requests must fail cleanly. */
  CHECK(alloc.Allocate(0u, 16u, mosaic::AllocTag::General) == nullptr);
  constexpr std::size_t kHugeAlign = (std::size_t{1} << (sizeof(std::size_t) * 8u - 1u)) + 1u;
  CHECK(alloc.Allocate(64u, kHugeAlign, mosaic::AllocTag::General) == nullptr);
  CHECK(alloc.Stats().total_allocs == 0u);

  struct AllocationRec {
    void *ptr;
    std::size_t bytes;
    std::size_t req_align;
    mosaic::AllocTag tag;
  };

  /* Exercise over-aligned requests (> alignof(std::max_align_t)) including
     page alignment and non-power-of-two alignments rounded up to power of 2. */
  const std::size_t alignments[] = {
      alignof(std::max_align_t) * 2u, 64u, 128u, 256u, 4096u, 24u, 48u, 96u};
  const mosaic::AllocTag tags[] = {mosaic::AllocTag::Rhi, mosaic::AllocTag::Physics,
                                   mosaic::AllocTag::Scene, mosaic::AllocTag::FrameGraph};

  std::vector<AllocationRec> recs;
  u64 expected_live = 0u;
  u64 expected_tag_live[static_cast<std::size_t>(mosaic::AllocTag::Count)] = {};

  for (std::size_t i = 0; i < std::size(alignments); ++i) {
    const std::size_t bytes = 100u + i * 37u;
    const std::size_t align = alignments[i];
    const mosaic::AllocTag tag = tags[i % std::size(tags)];
    void *ptr = alloc.Allocate(bytes, align, tag);
    REQUIRE(ptr != nullptr);

    /* Non-power-of-two alignments round up to next power of two >= align. */
    std::size_t eff_align = align < alignof(void *) ? alignof(void *) : align;
    if ((eff_align & (eff_align - 1u)) != 0u) {
      std::size_t pow2 = alignof(void *);
      while (pow2 < eff_align)
        pow2 <<= 1u;
      eff_align = pow2;
    }
    CHECK((reinterpret_cast<std::uintptr_t>(ptr) % eff_align) == 0u);
    std::memset(ptr, static_cast<int>(0x20u + i), bytes);

    expected_live += bytes;
    expected_tag_live[static_cast<std::size_t>(tag)] += bytes;
    recs.push_back({ptr, bytes, eff_align, tag});
  }

  const u64 peak_expected = expected_live;
  CHECK(alloc.Stats().live_bytes == expected_live);
  CHECK(alloc.Stats().peak_bytes == peak_expected);
  CHECK(alloc.Stats().total_allocs == recs.size());
  for (mosaic::AllocTag tag : tags) {
    CHECK(alloc.LiveBytesForTag(tag) == expected_tag_live[static_cast<std::size_t>(tag)]);
  }

  /* Free half and verify peak_bytes remains at the high-water mark. */
  for (std::size_t i = 0; i < recs.size(); i += 2u) {
    alloc.Deallocate(recs[i].ptr, recs[i].bytes, recs[i].tag);
    expected_live -= recs[i].bytes;
    expected_tag_live[static_cast<std::size_t>(recs[i].tag)] -= recs[i].bytes;
  }
  CHECK(alloc.Stats().live_bytes == expected_live);
  CHECK(alloc.Stats().peak_bytes == peak_expected);
  for (mosaic::AllocTag tag : tags) {
    CHECK(alloc.LiveBytesForTag(tag) == expected_tag_live[static_cast<std::size_t>(tag)]);
  }

  /* Free remainder and verify zero leaks across all tags. */
  for (std::size_t i = 1; i < recs.size(); i += 2u) {
    alloc.Deallocate(recs[i].ptr, recs[i].bytes, recs[i].tag);
  }
  CHECK(alloc.Stats().live_bytes == 0u);
  CHECK(alloc.Stats().peak_bytes == peak_expected);
  CHECK(alloc.Stats().total_frees == recs.size());
  for (mosaic::AllocTag tag : tags) {
    CHECK(alloc.LiveBytesForTag(tag) == 0u);
  }
  CHECK(alloc.HasZeroLeaks());
}
