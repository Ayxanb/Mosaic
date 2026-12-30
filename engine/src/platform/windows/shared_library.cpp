#include <mosaic/platform/shared_library.hpp>

#include "win_internal.hpp"
#include "platform_log.hpp"

#include <filesystem>

#if MOSAIC_WINDOWS_TU

namespace mosaic::platform {

LibHandle LoadSharedLibrary(PathArg path) {
  const auto native = PathFromUtf8<std::filesystem::path>(path.Utf8());
  HMODULE mod = ::LoadLibraryW(native.c_str());
  if (!mod)
    MOSAIC_LOG_ERROR(logcat::LogPlatform, "Loading shared library '{}' failed: {}", path.Utf8(),
                     Win32ErrorText(::GetLastError()));
  return reinterpret_cast<LibHandle>(mod);
}

void *GetSymbol(LibHandle lib, const char *name) {
  if (!lib || !name)
    return nullptr;
  return reinterpret_cast<void *>(::GetProcAddress(reinterpret_cast<HMODULE>(lib), name));
}

void UnloadSharedLibrary(LibHandle lib) {
  if (lib)
    ::FreeLibrary(reinterpret_cast<HMODULE>(lib));
}

bool AddressInLibrary(LibHandle lib, const void *address) {
  HMODULE owner = nullptr;
  return lib && address &&
         ::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                  GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                              reinterpret_cast<LPCWSTR>(address), &owner) &&
         owner == reinterpret_cast<HMODULE>(lib);
}

} /* namespace mosaic::platform */

#endif /* MOSAIC_WINDOWS_TU */
