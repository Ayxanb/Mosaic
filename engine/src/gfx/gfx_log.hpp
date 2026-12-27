#pragma once

/* Log categories owned by the graphics module. */
#include <mosaic/base/logging.hpp>

namespace mosaic::logcat {

MOSAIC_LOG_CATEGORY(LogRender, "Render", ::mosaic::logging::Priority::Trace);

} /* namespace mosaic::logcat */
