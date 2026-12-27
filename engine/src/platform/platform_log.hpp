#pragma once

/* Log categories owned by the platform module. */
#include <mosaic/base/logging.hpp>

namespace mosaic::logcat {

MOSAIC_LOG_CATEGORY(LogPlatform, "Platform", ::mosaic::logging::Priority::Trace);
MOSAIC_LOG_CATEGORY(LogWindow, "Window", ::mosaic::logging::Priority::Trace);
MOSAIC_LOG_CATEGORY(LogEvents, "Events", ::mosaic::logging::Priority::Trace);

} /* namespace mosaic::logcat */
