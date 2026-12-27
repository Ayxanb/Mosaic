#pragma once

#include <cstddef>
#include <optional>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/gfx_3d/depth_convention.hpp>
#include <mosaic/gfx_3d/ecs_render_sync.hpp>
#include <mosaic/gfx_3d/gpu_scene.hpp>
#include <mosaic/math/math.hpp>
#include <mosaic/spatial/bvh.hpp>

namespace mosaic::gfx_3d {

/// A hit against an entry's bounding box in a spatial::DynamicBvh.
struct PickHit {
  /// The id the entry was inserted with.
  u64 id = 0u;
  /// World units along the ray to where it enters the box.
  f32 distance = 0.0f;
  glm::vec3 point{0.0f};
};

/// Unprojects a top-left-origin pixel into a unit world-space ray starting on the near plane.
/// reverse_z selects near = 1, far = 0 (the engine convention) or near = 0, far = 1. Returns a
/// default Ray for non-finite input, an empty viewport or a degenerate matrix.
[[nodiscard]] MOSAIC_GFX_3D_API Ray ScreenPointToRay(glm::vec2 mouse_px, glm::vec2 viewport_px,
                                                     const glm::mat4 &inv_view_proj,
                                                     bool reverse_z = true) noexcept;

/// Closest box hit along ray within max_dist. Returns std::nullopt when nothing is hit or the ray
/// or max_dist is invalid.
[[nodiscard]] MOSAIC_GFX_3D_API std::optional<PickHit>
PickNearest(const spatial::DynamicBvh &bvh, const Ray &ray, f32 max_dist = 10000.0f) noexcept;

/// All box hits within max_dist, sorted by distance then id; empty for an invalid ray or max_dist.
[[nodiscard]] MOSAIC_GFX_3D_API std::vector<PickHit>
PickAll(const spatial::DynamicBvh &bvh, const Ray &ray, f32 max_dist = 10000.0f);

/// The entity under a viewport position.
struct EntityHit {
  ecs::Entity entity{};
  /// World units from the camera's near plane along the ray.
  f32 hit_distance = 0.0f;
  glm::vec3 world_pos{0.0f};
};

/// Finds rendered entities under a viewport position by the bounding boxes of their meshes, which
/// turn with the entity. Boxes are what is hit, not triangles.
class MOSAIC_GFX_3D_API EntityPicker {
public:
  /// Indexes the entities EcsRenderSync::SubmitRenderables would submit, replacing the previous
  /// ones. Picks see the world as it was at the last call.
  void Rebuild(const ecs::World &world, const GpuScene &scene);

  [[nodiscard]] std::size_t Count() const noexcept { return entries_.size(); }

  /// Nearest entity at viewport_uv, (0, 0) being the top left and (1, 1) the bottom right corner,
  /// among those sharing a layer with layer_mask. An entity whose box contains the ray's start,
  /// such as a room around the camera, is returned only when nothing else is hit. Returns
  /// std::nullopt when nothing is hit or viewport_uv is outside the viewport.
  [[nodiscard]] std::optional<EntityHit> Pick(glm::vec2 viewport_uv, const RenderCameraDesc &camera,
                                              f32 max_distance = 10000.0f,
                                              u32 layer_mask = 0xFFFFFFFFu) const;

private:
  struct Entry {
    ecs::Entity entity{};
    u32 layer_mask = 0u;
    world::AABB box{};      // in the space to_box leads to
    glm::mat4 to_box{1.0f}; // from world space
  };
  std::vector<Entry> entries_;
  spatial::DynamicBvh bvh_; // ids are indices into entries_
};

} // namespace mosaic::gfx_3d
