#include <mosaic/gfx_3d/scene_components.hpp>

#include <mosaic/gfx_3d/components.hpp>
#include <mosaic/gfx_3d/mesh_assets.hpp>
#include <mosaic/serialize/type_registry.hpp>

namespace mosaic::gfx_3d {

VoidResult RegisterSceneComponents(serialize::TypeRegistry &types) {
  MOSAIC_TRY(types.Register<ecs::LightComponent>("light", "Light", "Rendering"));
  MOSAIC_TRY(types.Register<ecs::CameraComponent>("camera", "Camera", "Rendering"));
  return types.Register<ecs::MeshAssetComponent>("mesh", "Mesh", "Rendering");
}

} /* namespace mosaic::gfx_3d */
