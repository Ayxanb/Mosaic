#include "win_internal.hpp"
#if MOSAIC_WINDOWS_TU

#include <mosaic/platform/virtual_memory.hpp>

namespace mosaic::platform::vm {

namespace {
struct SystemVmInfo {
  u64 page_size = 4096;
  u64 granularity = 65536;

  SystemVmInfo() noexcept {
    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    if (info.dwPageSize > 0)
      page_size = info.dwPageSize;
    if (info.dwAllocationGranularity > 0)
      granularity = info.dwAllocationGranularity;
  }
};

const SystemVmInfo &GetVmInfo() noexcept {
  static const SystemVmInfo info;
  return info;
}
} /* namespace */

u64 PageSize() noexcept { return GetVmInfo().page_size; }
u64 AllocationGranularity() noexcept { return GetVmInfo().granularity; }

void *Reserve(u64 bytes) noexcept {
  if (bytes == 0)
    return nullptr;
  return VirtualAlloc(nullptr, static_cast<SIZE_T>(bytes), MEM_RESERVE, PAGE_NOACCESS);
}

bool Commit(void *addr, u64 bytes) noexcept {
  if (!addr || bytes == 0)
    return false;
  return VirtualAlloc(addr, static_cast<SIZE_T>(bytes), MEM_COMMIT, PAGE_READWRITE) != nullptr;
}

bool Decommit(void *addr, u64 bytes) noexcept {
  if (!addr || bytes == 0)
    return false;
  return VirtualFree(addr, static_cast<SIZE_T>(bytes), MEM_DECOMMIT) != 0;
}

bool ProtectNoAccess(void *addr, u64 bytes) noexcept {
  if (!addr || bytes == 0)
    return false;
  DWORD old_protect = 0;
  return VirtualProtect(addr, static_cast<SIZE_T>(bytes), PAGE_NOACCESS, &old_protect) != 0;
}

void Release(void *addr, u64 /*reserved_bytes*/) noexcept {
  if (!addr)
    return;
  VirtualFree(addr, 0, MEM_RELEASE);
}

} /* namespace mosaic::platform::vm */

#endif /* MOSAIC_WINDOWS_TU */
