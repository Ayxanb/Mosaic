#pragma once

// Public module descriptor entry point for the bridge between animation and physics.

#include <mosaic/base/defines.hpp>
#include <mosaic/modules/module.hpp>

namespace mosaic::anim_physics {

/// Module "mosaic.anim_physics", which needs "mosaic.physics" and "mosaic.animation": lets
/// FootPlacementComponent find the ground in the physics scene, unless the app already has an
/// animation::GroundQuery, and registers the ragdoll components and system.
[[nodiscard]] MOSAIC_ANIM_PHYSICS_API mosaic::ModuleDesc MakeAnimPhysicsModuleDesc();

} // namespace mosaic::anim_physics
