#pragma once

// Public module descriptor entry point for Mosaic's Jolt-backed physics module.

#include <mosaic/base/defines.hpp>
#include <mosaic/modules/module.hpp>

namespace mosaic::physics {

/// Module "mosaic.physics": adds a physics::Scene resource, configured by a PhysicsConfig when the
/// app has one, and registers the physics components and systems.
[[nodiscard]] MOSAIC_PHYSICS_API mosaic::ModuleDesc MakePhysicsModuleDesc();

} // namespace mosaic::physics
