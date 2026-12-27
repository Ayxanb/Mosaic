#include <mosaic/base/version.hpp>

namespace mosaic {

EngineVersion GetEngineVersion() noexcept {
  EngineVersion version = GetHeaderVersion();
  version.git_sha = MOSAIC_GIT_HASH;
  return version;
}

} /* namespace mosaic */
