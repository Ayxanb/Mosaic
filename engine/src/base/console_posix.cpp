/* platform::console lives in mosaic_base beside the logger that writes through it. */
#include <mosaic/base/console.hpp>

#if !defined(MOSAIC_PLATFORM_WINDOWS)

#include <cstdio>

namespace mosaic::platform {

namespace console {

bool Initialize() { return true; }
void Close() {}
void WriteDebugger(std::string_view /*msg*/) {}

u32 Write(std::string_view msg, u16 /*color*/) {
  return static_cast<u32>(std::fwrite(msg.data(), 1, msg.size(), stdout));
}

u32 WriteError(std::string_view msg, u16 /*color*/) {
  return static_cast<u32>(std::fwrite(msg.data(), 1, msg.size(), stderr));
}

} /* namespace console */

} /* namespace mosaic::platform */

#endif
