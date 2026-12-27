#pragma once

/* Log categories owned by the scene module. */
#include <mosaic/base/logging.hpp>

namespace mosaic::logcat {

MOSAIC_LOG_CATEGORY(LogScene, "Scene", ::mosaic::logging::Priority::Trace);

} /* namespace mosaic::logcat */
