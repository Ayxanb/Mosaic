#pragma once

// Public module descriptor entry point for Mosaic's AI and navigation module.

#include <mosaic/base/defines.hpp>
#include <mosaic/modules/module.hpp>

namespace mosaic::ai {

/// Module "mosaic.ai": registers the crowd, perception and navigation components and their systems,
/// plus the behavior tree system.
[[nodiscard]] MOSAIC_AI_API mosaic::ModuleDesc MakeAiModuleDesc();

} // namespace mosaic::ai
