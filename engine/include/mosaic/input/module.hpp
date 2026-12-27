#pragma once

// Public module descriptor entry point for Mosaic's input module.

#include <mosaic/base/defines.hpp>
#include <mosaic/modules/module.hpp>

namespace mosaic::input {

/// Module "mosaic.input": adds an input::ActionMap resource and a system in the "Input" stage that
/// samples gamepads and updates the actions each frame.
[[nodiscard]] MOSAIC_INPUT_API mosaic::ModuleDesc MakeInputModuleDesc();

} // namespace mosaic::input
