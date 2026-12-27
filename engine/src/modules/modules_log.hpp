#pragma once

/* Log categories owned by the modules module. */
#include <mosaic/base/logging.hpp>

namespace mosaic::logcat {

MOSAIC_LOG_CATEGORY(LogModules, "Modules", ::mosaic::logging::Priority::Trace);

} /* namespace mosaic::logcat */
