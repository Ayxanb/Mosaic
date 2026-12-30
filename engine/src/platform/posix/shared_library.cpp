#include <mosaic/base/defines.hpp>
#if !defined(MOSAIC_PLATFORM_WINDOWS)

#include <mosaic/platform/shared_library.hpp>

#include <dlfcn.h>
#if defined(__GLIBC__)
#include <link.h>
#endif
#include <string>

#include "platform_log.hpp"

namespace mosaic::platform {

LibHandle LoadSharedLibrary(PathArg path) {
  const std::string native(path.Utf8());
  void *handle = dlopen(native.c_str(), RTLD_NOW | RTLD_LOCAL);
  if (!handle) {
    const char *err = dlerror();
    MOSAIC_LOG_ERROR(logcat::LogPlatform, "Loading shared library '{}' failed: {}", path.Utf8(),
                     err ? err : "unknown dlopen error");
  }
  return handle;
}

void *GetSymbol(LibHandle lib, const char *name) {
  if (!lib || !name)
    return nullptr;
  return dlsym(lib, name);
}

void UnloadSharedLibrary(LibHandle lib) {
  if (lib)
    dlclose(lib);
}

bool AddressInLibrary(LibHandle lib, const void *address) {
  if (!lib || !address)
    return false;
#if defined(__GLIBC__)
  struct link_map *lib_map = nullptr;
  if (::dlinfo(lib, RTLD_DI_LINKMAP, &lib_map) != 0 || !lib_map)
    return false;
  Dl_info info{};
  void *addr_map = nullptr;
  if (::dladdr1(address, &info, &addr_map, RTLD_DL_LINKMAP) == 0 || !addr_map)
    return false;
  return static_cast<const void *>(lib_map) == addr_map;
#else
  Dl_info info{};
  if (dladdr(address, &info) == 0 || !info.dli_fname)
    return false;
  /* RTLD_NOLOAD returns the handle of an already loaded image and adds a reference. */
  void *owner = dlopen(info.dli_fname, RTLD_LAZY | RTLD_NOLOAD);
  if (!owner)
    return false;
  dlclose(owner);
  return owner == lib;
#endif
}

} /* namespace mosaic::platform */

#endif
