#pragma once

/* Log categories owned by the app module. */
#include <mosaic/base/logging.hpp>

namespace mosaic::logcat {

MOSAIC_LOG_CATEGORY(LogApp, "App", ::mosaic::logging::Priority::Trace);

} /* namespace mosaic::logcat */
