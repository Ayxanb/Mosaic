#pragma once

/* Log categories owned by the assets module. */
#include <mosaic/base/logging.hpp>

namespace mosaic::logcat {

MOSAIC_LOG_CATEGORY(LogAssets, "Assets", ::mosaic::logging::Priority::Trace);
MOSAIC_LOG_CATEGORY(LogPacks, "Packs", ::mosaic::logging::Priority::Trace);

} /* namespace mosaic::logcat */
