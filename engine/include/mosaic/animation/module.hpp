#pragma once

// Public module descriptor entry point for Mosaic's skeletal animation module.

#include <mosaic/base/defines.hpp>
#include <mosaic/modules/module.hpp>

namespace mosaic::animation {

/// Module "mosaic.animation": registers the animation components and the locomotion, animator and
/// root motion systems.
[[nodiscard]] MOSAIC_ANIMATION_API mosaic::ModuleDesc MakeAnimationModuleDesc();

} // namespace mosaic::animation
