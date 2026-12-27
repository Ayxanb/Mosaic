/* Runs before main, which belongs to the headless example: exits with 4 when the installed
   headers and the linked library are not the same version. */

#include <cstdlib>

#include <mosaic/base/version.hpp>

namespace {

[[maybe_unused]] const bool kVersionChecked = [] {
  const mosaic::EngineVersion runtime = mosaic::GetEngineVersion();
  const mosaic::EngineVersion header = mosaic::GetHeaderVersion();
  if (runtime.major != header.major || runtime.minor != header.minor ||
      runtime.patch != header.patch || runtime.string != header.string)
    std::exit(4);
  return true;
}();

} /* namespace */
