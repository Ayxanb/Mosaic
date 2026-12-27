#pragma once

#include <mosaic/assets/mesh_loader.hpp>
#include <mosaic/base/defines.hpp>

namespace mosaic::assets {

/// Box centred on the origin with edge lengths (sx, sy, sz), CCW front faces, Y up. In all
/// generators a non-positive size falls back to the default argument.
[[nodiscard]] MOSAIC_ASSETS_API LoadedMesh MakeBoxMesh(f32 sx = 1.0f, f32 sy = 1.0f, f32 sz = 1.0f);

/// Horizontal XZ plane facing +Y, split into seg_x by seg_z quads (at least 1 each).
[[nodiscard]] MOSAIC_ASSETS_API LoadedMesh MakePlaneMesh(f32 width = 10.0f, f32 depth = 10.0f,
                                                         u32 seg_x = 1, u32 seg_z = 1);

/// UV sphere; slices is at least 3 and stacks at least 2.
[[nodiscard]] MOSAIC_ASSETS_API LoadedMesh MakeSphereMesh(f32 radius = 0.5f, u32 slices = 24,
                                                          u32 stacks = 16);

/// Capped cylinder along Y; slices is at least 3.
[[nodiscard]] MOSAIC_ASSETS_API LoadedMesh MakeCylinderMesh(f32 radius = 0.5f, f32 height = 1.0f,
                                                            u32 slices = 24);

} // namespace mosaic::assets
