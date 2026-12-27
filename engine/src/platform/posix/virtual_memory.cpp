#include <mosaic/base/defines.hpp>
#if !defined(MOSAIC_PLATFORM_WINDOWS)

#include <mosaic/platform/virtual_memory.hpp>

#include <sys/mman.h>
#include <unistd.h>

namespace mosaic::platform::vm {

u64 PageSize() noexcept {
  static const u64 page = []() noexcept -> u64 {
    const long sz = sysconf(_SC_PAGESIZE);
    return sz > 0 ? static_cast<u64>(sz) : 4096u;
  }();
  return page;
}

u64 AllocationGranularity() noexcept { return PageSize(); }

void *Reserve(u64 bytes) noexcept {
  if (bytes == 0)
    return nullptr;
  void *p =
      mmap(nullptr, static_cast<size_t>(bytes), PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  return p == MAP_FAILED ? nullptr : p;
}

bool Commit(void *addr, u64 bytes) noexcept {
  if (!addr || bytes == 0)
    return false;
  return mprotect(addr, static_cast<size_t>(bytes), PROT_READ | PROT_WRITE) == 0;
}

bool Decommit(void *addr, u64 bytes) noexcept {
  if (!addr || bytes == 0)
    return false;
  (void)madvise(addr, static_cast<size_t>(bytes), MADV_DONTNEED);
  return mprotect(addr, static_cast<size_t>(bytes), PROT_NONE) == 0;
}

bool ProtectNoAccess(void *addr, u64 bytes) noexcept {
  if (!addr || bytes == 0)
    return false;
  return mprotect(addr, static_cast<size_t>(bytes), PROT_NONE) == 0;
}

void Release(void *addr, u64 reserved_bytes) noexcept {
  if (!addr || reserved_bytes == 0)
    return;
  (void)munmap(addr, static_cast<size_t>(reserved_bytes));
}

} /* namespace mosaic::platform::vm */

#endif
