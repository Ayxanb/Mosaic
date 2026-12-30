#pragma once

// ECS-to-GpuScene synchronization bridge: submits visible mesh references to
// GpuScene, extracts clustered point/spot lights and directional sunlight, and
// resolves the active Reverse-Z camera.

#include <unordered_map>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/reflect.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/gfx_3d/clustered_lighting.hpp>
#include <mosaic/gfx_3d/components.hpp>
#include <mosaic/gfx_3d/gpu_scene.hpp>

namespace mosaic::ecs {

/// Binds an entity to GpuScene mesh and material handles. Serialized as {index, version} pairs,
/// which resolve only in a GpuScene populated in the same order as the one that was saved.
struct RenderMeshRefComponent {
  gfx_3d::MeshHandle mesh{};
  gfx_3d::MaterialHandle material{};
  bool visible = true;
  bool casts_shadow = true;
  u32 layer_mask = 0xFFFFFFFFu;
};

} // namespace mosaic::ecs

MOSAIC_REFLECT_BEGIN(::mosaic::ecs::RenderMeshRefComponent)
MOSAIC_REFLECT_FIELD(mesh)
MOSAIC_REFLECT_FIELD(material)
MOSAIC_REFLECT_FIELD(visible)
MOSAIC_REFLECT_FIELD(casts_shadow)
MOSAIC_REFLECT_FIELD(layer_mask)
MOSAIC_REFLECT_END()

namespace mosaic::gfx_3d {

/// Camera for one frame: unjittered Reverse-Z projection.
struct RenderCameraDesc {
  glm::mat4 view{1.0f};
  glm::mat4 proj{1.0f};
  glm::vec3 position{0.0f};
  /// Vertical field of view in radians.
  f32 fovy_rad = 1.04719755f;
  f32 near_z = 0.1f;
  f32 far_z = 250.0f;
  /// ecs::World::Origin() of the world that view and position belong to. Forward3DPipeline follows
  /// a change of it between two frames, so that what it remembers of the last one stays in place.
  glm::dvec3 world_origin{0.0};
};

/// The directional light of a frame.
struct DirectionalSunDesc {
  /// World space, pointing toward the sun.
  glm::vec3 direction{0.45f, 0.72f, 0.52f};
  /// Linear RGB.
  glm::vec3 color{1.0f, 0.95f, 0.88f};
  f32 intensity = 3.2f;
};

/// Camera, sun and lights filled by EcsRenderSync::SyncFrame.
struct EcsFrameInputs {
  RenderCameraDesc camera{};
  DirectionalSunDesc sun{};
  /// Views the out_lights vector passed to SyncFrame; valid until it is modified.
  std::span<const GpuLight> lights{};
};

/// Counters returned by EcsRenderSync::SyncFrame.
struct EcsSyncStats {
  u32 renderables_submitted = 0u;
  u32 lights_extracted = 0u;
  bool camera_found = false;
};

/// Deprecated and no longer read or written: motion vectors come from
/// WorldTransformComponent::prev_world. Call EcsRenderSync without it.
struct [[deprecated(
    "leave out the cache: motion vectors come from WorldTransformComponent::prev_world")]]
PrevTransformCache {
  std::unordered_map<u64, glm::mat4> prev_models{};
  std::unordered_map<u64, glm::mat4> curr_models{};

  void Clear() noexcept {
    prev_models.clear();
    curr_models.clear();
  }
};

/// Stateless bridge from ECS components to GpuScene and per-frame render inputs. World matrices
/// come from WorldTransformComponent, else TransformComponent, else identity.
class MOSAIC_GFX_3D_API EcsRenderSync {
public:
  /// Submits every visible RenderMeshRefComponent with valid handles to scene, clearing the queue
  /// first unless clear_queue is false, and returns the number submitted.
  ///
  /// An entity whose WorldTransformComponent changed since the last call gets motion vectors from
  /// prev_world, which then takes the current matrix: an entity that no longer moves has none in
  /// the next frame, whether or not UpdateTransforms ran in between. So call this once per frame
  /// and world, and draw further views from the same scene. If transforms are updated several times
  /// per frame, capture_previous belongs to the first update only.
  static u32 SubmitRenderables(ecs::World &world, GpuScene &scene, bool clear_queue = true);
  /// Deprecated: prev_cache is ignored.
  MOSAIC_ALLOW_DEPRECATED_BEGIN
  [[deprecated(
      "leave out the cache: motion vectors come from WorldTransformComponent::prev_world")]]
  static u32 SubmitRenderables(ecs::World &world, GpuScene &scene, bool clear_queue,
                               PrevTransformCache *prev_cache);
  MOSAIC_ALLOW_DEPRECATED_END

  /// Appends a world-space GpuLight for every enabled point and spot light with positive intensity
  /// and range, and returns how many.
  static u32 ExtractLights(ecs::World &world, std::vector<GpuLight> &out_lights,
                           bool clear_output = true);

  /// Takes color and intensity from the first enabled directional light with positive intensity,
  /// and direction from its transform if it has one. Returns false and leaves out_sun unchanged
  /// when there is none.
  static bool ExtractDirectionalSun(ecs::World &world, DirectionalSunDesc &out_sun);

  /// ExtractLights and ExtractDirectionalSun in one pass over the lights; returns the number of
  /// point and spot lights.
  static u32 ExtractLightsAndSun(ecs::World &world, std::vector<GpuLight> &out_lights,
                                 DirectionalSunDesc &out_sun, bool clear_output = true);

  /// Fills out_camera from the primary camera. An entity with a transform is viewed from it
  /// (CameraComponent position, yaw and pitch are then ignored), otherwise from the component's
  /// pose. A non-positive aspect is treated as 16:9. Returns false and leaves out_camera unchanged
  /// when no camera is active.
  static bool ExtractActiveCamera(ecs::World &world, f32 aspect, RenderCameraDesc &out_camera);

  /// SubmitRenderables (clearing the queue), ExtractLightsAndSun (clearing out_lights) and
  /// ExtractActiveCamera in one call. Without a sun or camera the corresponding out_frame member
  /// keeps its previous value, except for camera.world_origin.
  static EcsSyncStats SyncFrame(ecs::World &world, GpuScene &scene,
                                std::vector<GpuLight> &out_lights, f32 aspect,
                                EcsFrameInputs &out_frame);
  /// Deprecated: prev_cache is ignored.
  MOSAIC_ALLOW_DEPRECATED_BEGIN
  [[deprecated(
      "leave out the cache: motion vectors come from WorldTransformComponent::prev_world")]]
  static EcsSyncStats SyncFrame(ecs::World &world, GpuScene &scene,
                                std::vector<GpuLight> &out_lights, f32 aspect,
                                EcsFrameInputs &out_frame, PrevTransformCache *prev_cache);
  MOSAIC_ALLOW_DEPRECATED_END
};

} // namespace mosaic::gfx_3d
