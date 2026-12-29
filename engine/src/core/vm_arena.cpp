#include <mosaic/core/vm_arena.hpp>

#include <algorithm>
#include <bit>

#include <mosaic/platform/virtual_memory.hpp>

namespace mosaic::core {
namespace {

u64 NormalizeAlign(u64 align) noexcept {
  if (align == 0)
    return alignof(std::max_align_t);
  /* Reject alignments above the largest power of two representable in u64;
     round all other non-power-of-two alignments up via std::bit_ceil so
     over-aligned requests (>16) are never silently downgraded. */
  if (align > (u64{1} << 63))
    return 0;
  return std::bit_ceil(align);
}

bool CheckedAlignUp(u64 value, u64 align, u64 &out) noexcept {
  if (align == 0 || (align & (align - 1)) != 0)
    return false;
  const u64 mask = align - 1;
  if (value > U64_MAX - mask)
    return false;
  out = (value + mask) & ~mask;
  return true;
}

} /* namespace */

VmLinearArena::VmLinearArena(u64 capacity_bytes, u64 commit_granule, bool guard_page) noexcept {
  (void)Init(capacity_bytes, commit_granule, guard_page);
}

VmLinearArena::~VmLinearArena() { Release(); }

VmLinearArena::VmLinearArena(VmLinearArena &&other) noexcept
    : base_(other.base_), capacity_(other.capacity_), reserved_(other.reserved_),
      commit_granule_(other.commit_granule_),
      offset_(other.offset_.load(std::memory_order_relaxed)),
      committed_(other.committed_.load(std::memory_order_relaxed)) {
  other.base_ = nullptr;
  other.capacity_ = 0;
  other.reserved_ = 0;
  other.offset_.store(0, std::memory_order_relaxed);
  other.committed_.store(0, std::memory_order_relaxed);
}

VmLinearArena &VmLinearArena::operator=(VmLinearArena &&other) noexcept {
  if (this == &other)
    return *this;
  Release();
  base_ = other.base_;
  capacity_ = other.capacity_;
  reserved_ = other.reserved_;
  commit_granule_ = other.commit_granule_;
  offset_.store(other.offset_.load(std::memory_order_relaxed), std::memory_order_relaxed);
  committed_.store(other.committed_.load(std::memory_order_relaxed), std::memory_order_relaxed);
  other.base_ = nullptr;
  other.capacity_ = 0;
  other.reserved_ = 0;
  other.offset_.store(0, std::memory_order_relaxed);
  other.committed_.store(0, std::memory_order_relaxed);
  return *this;
}

bool VmLinearArena::Init(u64 capacity_bytes, u64 commit_granule, bool guard_page) noexcept {
  if (capacity_bytes == 0)
    return false;

  const u64 page = platform::vm::PageSize();
  u64 cap = 0;
  if (!CheckedAlignUp(capacity_bytes, page, cap))
    return false;

  u64 granule = 0;
  if (!CheckedAlignUp(std::max(commit_granule, page), page, granule))
    return false;

  const u64 guard = guard_page ? page : 0u;
  if (guard > U64_MAX - cap)
    return false;
  const u64 reserved = cap + guard;

  void *mem = platform::vm::Reserve(reserved);
  if (!mem)
    return false;

  Release();
  base_ = static_cast<u8 *>(mem);
  capacity_ = cap;
  reserved_ = reserved;
  commit_granule_ = granule;
  offset_.store(0, std::memory_order_relaxed);
  committed_.store(0, std::memory_order_relaxed);
  return true;
}

void VmLinearArena::Release() noexcept {
  if (base_) {
    platform::vm::Release(base_, reserved_);
    base_ = nullptr;
    capacity_ = 0;
    reserved_ = 0;
    offset_.store(0, std::memory_order_relaxed);
    committed_.store(0, std::memory_order_relaxed);
  }
}

bool VmLinearArena::EnsureCommitted(u64 required_bytes) noexcept {
  if (required_bytes <= committed_.load(std::memory_order_acquire))
    return true;
  if (required_bytes > capacity_)
    return false;

  std::scoped_lock lock(commit_mutex_);
  const u64 cur = committed_.load(std::memory_order_relaxed);
  if (required_bytes <= cur)
    return true;

  u64 aligned_target = 0;
  const u64 target = CheckedAlignUp(required_bytes, commit_granule_, aligned_target)
                         ? std::min(aligned_target, capacity_)
                         : capacity_;
  const u64 delta = target - cur;
  if (!platform::vm::Commit(base_ + cur, delta))
    return false;
  committed_.store(target, std::memory_order_release);
  return true;
}

void *VmLinearArena::Alloc(u64 bytes, u64 align) noexcept {
  if (!base_ || bytes == 0)
    return nullptr;
  align = NormalizeAlign(align);
  if (align == 0)
    return nullptr;
  const u64 cur = offset_.load(std::memory_order_relaxed);
  const u64 base_val = reinterpret_cast<u64>(base_);
  if (cur > U64_MAX - base_val)
    return nullptr;
  u64 aligned_addr = 0;
  if (!CheckedAlignUp(base_val + cur, align, aligned_addr))
    return nullptr;
  const u64 aligned = aligned_addr - base_val;
  if (aligned > capacity_ || bytes > capacity_ - aligned)
    return nullptr;
  const u64 next = aligned + bytes;
  if (!EnsureCommitted(next))
    return nullptr;
  offset_.store(next, std::memory_order_relaxed);
  return base_ + aligned;
}

void *VmLinearArena::AllocConcurrent(u64 bytes, u64 align) noexcept {
  if (!base_ || bytes == 0)
    return nullptr;
  align = NormalizeAlign(align);
  if (align == 0)
    return nullptr;
  const u64 base_val = reinterpret_cast<u64>(base_);
  u64 cur = offset_.load(std::memory_order_relaxed);
  for (;;) {
    if (cur > U64_MAX - base_val)
      return nullptr;
    u64 aligned_addr = 0;
    if (!CheckedAlignUp(base_val + cur, align, aligned_addr))
      return nullptr;
    const u64 aligned = aligned_addr - base_val;
    if (aligned > capacity_ || bytes > capacity_ - aligned)
      return nullptr;
    const u64 next = aligned + bytes;
    if (offset_.compare_exchange_weak(cur, next, std::memory_order_acq_rel,
                                      std::memory_order_relaxed)) {
      if (!EnsureCommitted(next)) {
        u64 expected = next;
        (void)offset_.compare_exchange_strong(expected, cur, std::memory_order_acq_rel,
                                              std::memory_order_relaxed);
        return nullptr;
      }
      return base_ + aligned;
    }
  }
}

void VmLinearArena::Reset(bool decommit) noexcept {
  if (!base_)
    return;
  if (decommit) {
    std::scoped_lock lock(commit_mutex_);
    offset_.store(0, std::memory_order_release);
    const u64 cur = committed_.load(std::memory_order_relaxed);
    if (cur > 0) {
      if (platform::vm::Decommit(base_, cur)) {
        committed_.store(0, std::memory_order_release);
      }
    }
    return;
  }
  offset_.store(0, std::memory_order_release);
}

} /* namespace mosaic::core */
