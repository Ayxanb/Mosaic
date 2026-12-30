#pragma once

#include <mosaic/base/error.hpp>
#include <mosaic/base/export.hpp>

namespace mosaic::serialize {
class TypeRegistry;
} // namespace mosaic::serialize

namespace mosaic::gfx_3d {

/// Registers the components that scenes are drawn from, under CurrentModuleId(): "light", "camera"
/// and "mesh" (MeshAssetComponent). Every program that reads the same scenes needs the same names.
[[nodiscard]] MOSAIC_GFX_3D_API VoidResult RegisterSceneComponents(serialize::TypeRegistry &types);

} // namespace mosaic::gfx_3d
