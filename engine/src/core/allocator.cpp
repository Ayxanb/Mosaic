#include <mosaic/base/allocator.hpp>

#include <bit>
#include <cstdlib>

namespace mosaic {

namespace {
thread_local u32 tl_no_alloc_depth = 0;
thread_local bool tl_no_alloc_abort = false;
thread_local u64 tl_violations = 0;

void SubSaturating(std::atomic<u64> &counter, u64 delta) noexcept {
  u64 cur = counter.load(std::memory_order_relaxed);
  while (cur > 0u) {
    const u64 next = (cur >= delta) ? (cur - delta) : 0u;
    if (counter.compare_exchange_weak(cur, next, std::memory_order_relaxed,
                                      std::memory_order_relaxed)) {
      break;
    }
  }
}
} /* namespace */

ScopedNoAllocGuard::ScopedNoAllocGuard(bool fail_fast) noexcept
    : prev_fail_fast_(tl_no_alloc_abort) {
  ++tl_no_alloc_depth;
  tl_no_alloc_abort = fail_fast || tl_no_alloc_abort;
}

ScopedNoAllocGuard::~ScopedNoAllocGuard() noexcept {
  if (tl_no_alloc_depth > 0u)
    --tl_no_alloc_depth;
  tl_no_alloc_abort = prev_fail_fast_;
}

bool ScopedNoAllocGuard::IsActive() noexcept { return tl_no_alloc_depth > 0u; }
u64 ScopedNoAllocGuard::ViolationCount() noexcept { return tl_violations; }
void ScopedNoAllocGuard::ResetViolations() noexcept { tl_violations = 0u; }

void *TaggedHeapAllocator::Allocate(std::size_t bytes, std::size_t align, AllocTag tag) {
  if (tl_no_alloc_depth > 0u) {
    ++tl_violations;
    if (tl_no_alloc_abort)
      std::abort();
  }
  if (bytes == 0u)
    return nullptr;

  constexpr std::size_t kMaxPow2Align = std::size_t{1} << (sizeof(std::size_t) * 8u - 1u);
  if (align > kMaxPow2Align)
    return nullptr;

  std::size_t eff_align = (align < alignof(void *)) ? alignof(void *) : align;
  if ((eff_align & (eff_align - 1u)) != 0u) {
    eff_align = std::bit_ceil(eff_align);
  }

  void *ptr = nullptr;
#if defined(_WIN32)
  ptr = _aligned_malloc(bytes, eff_align);
#else
  if (posix_memalign(&ptr, eff_align, bytes) != 0)
    ptr = nullptr;
#endif
  if (!ptr)
    return nullptr;

  const u64 delta = static_cast<u64>(bytes);
  const u64 new_live = live_bytes_.fetch_add(delta, std::memory_order_relaxed) + delta;
  u64 peak = peak_bytes_.load(std::memory_order_relaxed);
  while (new_live > peak &&
         !peak_bytes_.compare_exchange_weak(peak, new_live, std::memory_order_relaxed,
                                            std::memory_order_relaxed)) {
  }
  total_allocs_.fetch_add(1u, std::memory_order_relaxed);

  const std::size_t idx = static_cast<std::size_t>(tag);
  if (idx < tag_live_bytes_.size()) {
    tag_live_bytes_[idx].fetch_add(delta, std::memory_order_relaxed);
  }
  return ptr;
}

void TaggedHeapAllocator::Deallocate(void *ptr, std::size_t bytes, AllocTag tag) noexcept {
  if (!ptr)
    return;
#if defined(_WIN32)
  _aligned_free(ptr);
#else
  std::free(ptr);
#endif

  const u64 delta = static_cast<u64>(bytes);
  SubSaturating(live_bytes_, delta);
  total_frees_.fetch_add(1u, std::memory_order_relaxed);

  const std::size_t idx = static_cast<std::size_t>(tag);
  if (idx < tag_live_bytes_.size()) {
    SubSaturating(tag_live_bytes_[idx], delta);
  }
}

AllocStats TaggedHeapAllocator::Stats() const noexcept {
  AllocStats stats{};
  stats.live_bytes = live_bytes_.load(std::memory_order_relaxed);
  stats.peak_bytes = peak_bytes_.load(std::memory_order_relaxed);
  stats.total_allocs = total_allocs_.load(std::memory_order_relaxed);
  stats.total_frees = total_frees_.load(std::memory_order_relaxed);
  return stats;
}

u64 TaggedHeapAllocator::LiveBytesForTag(AllocTag tag) const noexcept {
  const std::size_t idx = static_cast<std::size_t>(tag);
  if (idx >= tag_live_bytes_.size())
    return 0u;
  return tag_live_bytes_[idx].load(std::memory_order_relaxed);
}

} /* namespace mosaic */
