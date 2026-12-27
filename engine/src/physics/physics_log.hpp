#pragma once

/* Log categories owned by the physics module. */
#include <mosaic/base/logging.hpp>

namespace mosaic::logcat {

MOSAIC_LOG_CATEGORY(LogPhysics, "Physics", ::mosaic::logging::Priority::Trace);

} /* namespace mosaic::logcat */
