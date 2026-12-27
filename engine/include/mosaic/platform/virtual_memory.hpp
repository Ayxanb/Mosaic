#pragma once

// OS virtual memory primitives: reserve address space without committing RAM,
// commit/decommit pages on demand, and protect hardware guard pages.

#include <mosaic/base/defines.hpp>

namespace mosaic::platform::vm {

MOSAIC_PLATFORM_API u64 PageSize() noexcept;
MOSAIC_PLATFORM_API u64 AllocationGranularity() noexcept;

/// Reserves inaccessible address space; nullptr on failure or for zero bytes.
MOSAIC_PLATFORM_API void *Reserve(u64 bytes) noexcept;

/// Makes [addr, addr + bytes) read/write, rounded out to whole pages.
MOSAIC_PLATFORM_API bool Commit(void *addr, u64 bytes) noexcept;

/// Returns physical backing to the OS while keeping the virtual reservation.
MOSAIC_PLATFORM_API bool Decommit(void *addr, u64 bytes) noexcept;

/// Marks `[addr, addr + bytes)` inaccessible so out-of-bounds touches fault.
MOSAIC_PLATFORM_API bool ProtectNoAccess(void *addr, u64 bytes) noexcept;

/// Releases an entire range previously returned by Reserve().
MOSAIC_PLATFORM_API void Release(void *addr, u64 reserved_bytes) noexcept;

} // namespace mosaic::platform::vm
