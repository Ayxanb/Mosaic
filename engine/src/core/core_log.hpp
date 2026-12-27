#pragma once

/* Log categories owned by the core module. */
#include <mosaic/base/logging.hpp>

namespace mosaic::logcat {

MOSAIC_LOG_CATEGORY(LogJobs, "Jobs", ::mosaic::logging::Priority::Trace);
MOSAIC_LOG_CATEGORY(LogCVar, "CVar", ::mosaic::logging::Priority::Trace);
MOSAIC_LOG_CATEGORY(LogCrash, "Crash", ::mosaic::logging::Priority::Trace);
MOSAIC_LOG_CATEGORY(LogMemory, "Memory", ::mosaic::logging::Priority::Trace);

} /* namespace mosaic::logcat */
