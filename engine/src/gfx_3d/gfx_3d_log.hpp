#pragma once

/* Log categories owned by the gfx_3d module. */
#include <mosaic/base/logging.hpp>

namespace mosaic::logcat {

MOSAIC_LOG_CATEGORY(LogRender3D, "Render3D", ::mosaic::logging::Priority::Trace);

} /* namespace mosaic::logcat */
