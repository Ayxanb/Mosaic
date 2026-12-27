#pragma once

/* Log categories owned by the input module. */
#include <mosaic/base/logging.hpp>

namespace mosaic::logcat {

MOSAIC_LOG_CATEGORY(LogInput, "Input", ::mosaic::logging::Priority::Trace);

} /* namespace mosaic::logcat */
