#pragma once

#include <mosaic/base/defines.hpp>
#include <mosaic/base/path_arg.hpp>

namespace mosaic::platform {

// Shared (dynamic) library loading. Thin OS abstraction over the platform
// dynamic linker so engine code (the project module host, plugins) never
// touches LoadLibrary/dlopen directly.

/// Opaque loaded library; nullptr means not loaded.
using LibHandle = void *;

/// Load a shared library by path. Returns nullptr on failure (logged). Win32: LoadLibraryW; POSIX:
/// dlopen.
MOSAIC_PLATFORM_API LibHandle LoadSharedLibrary(PathArg path);

/// Resolve an exported symbol by name. Returns nullptr if absent.
MOSAIC_PLATFORM_API void *GetSymbol(LibHandle lib, const char *name);

/// Unload a previously loaded library. No-op on nullptr.
MOSAIC_PLATFORM_API void UnloadSharedLibrary(LibHandle lib);

/// True when `address` lies inside the image of `lib` (code or static data).
[[nodiscard]] MOSAIC_PLATFORM_API bool AddressInLibrary(LibHandle lib, const void *address);

} // namespace mosaic::platform
