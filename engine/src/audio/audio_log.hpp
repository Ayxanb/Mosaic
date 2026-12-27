#pragma once

/* Log categories owned by the audio module. */
#include <mosaic/base/logging.hpp>

namespace mosaic::logcat {

MOSAIC_LOG_CATEGORY(LogAudio, "Audio", ::mosaic::logging::Priority::Trace);

} /* namespace mosaic::logcat */
