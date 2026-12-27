#include <mosaic/gfx_3d/ecs_render_sync.hpp>

#include <cmath>
#include <span>

#include <mosaic/ecs/components_core.hpp>
#include <mosaic/gfx_3d/camera_queries.hpp>

#include "entity_matrix.hpp"

namespace mosaic::gfx_3d {

namespace {

[[nodiscard]] glm::vec3 SafeNormalize(const glm::vec3 &v, const glm::vec3 &fallback) noexcept {
  const f32 len = glm::length(v);
  if (len > 1e-6f) {
    return v / len;
  }
  return fallback;
}

} /* namespace */

u32 EcsRenderSync::SubmitRenderables(ecs::World &world, GpuScene &scene, bool clear_queue,
                                     PrevTransformCache *prev_cache) {
  if (clear_queue) {
    scene.ClearQueue();
  }
  if (prev_cache != nullptr) {
    prev_cache->curr_models.clear();
  }

  auto emit_object = [&](ecs::Entity entity, const ecs::RenderMeshRefComponent &ref,
                         const glm::mat4 &model) {
    RenderObject obj{
        .model = model,
        .mesh = ref.mesh,
        .material = ref.material,
        .casts_shadow = ref.casts_shadow,
        .layer_mask = ref.layer_mask,
    };
    if (prev_cache != nullptr) {
      const u64 key = static_cast<u64>(entity.index) | (static_cast<u64>(entity.version) << 32u);
      if (const auto it = prev_cache->prev_models.find(key); it != prev_cache->prev_models.end()) {
        obj.prev_model = it->second;
        obj.has_prev_model = true;
      }
      prev_cache->curr_models[key] = model;
    }
    scene.Submit(obj);
  };

  u32 submitted = 0u;
  /* Fast path: entities with precomputed WorldTransformComponent. */
  for (auto [entity, ref, wt] :
       world.View<const ecs::RenderMeshRefComponent, const ecs::WorldTransformComponent>()) {
    if (!ref.visible || !ref.mesh.IsValid() || !ref.material.IsValid()) {
      continue;
    }
    emit_object(entity, ref, wt.world);
    ++submitted;
  }

  /* Fallback for renderables without a WorldTransformComponent. */
  for (auto [entity, ref] : world.View<const ecs::RenderMeshRefComponent>()) {
    if (world.Has<ecs::WorldTransformComponent>(entity)) {
      continue;
    }
    if (!ref.visible || !ref.mesh.IsValid() || !ref.material.IsValid()) {
      continue;
    }

    glm::mat4 model{1.0f};
    if (const auto *tr = world.TryGetConst<ecs::TransformComponent>(entity)) {
      model = ComposeLocalMatrix(*tr);
    }
    emit_object(entity, ref, model);
    ++submitted;
  }

  if (prev_cache != nullptr) {
    prev_cache->prev_models.swap(prev_cache->curr_models);
    prev_cache->curr_models.clear();
  }

  return submitted;
}

u32 EcsRenderSync::ExtractLights(ecs::World &world, std::vector<GpuLight> &out_lights,
                                 bool clear_output) {
  if (clear_output) {
    out_lights.clear();
  }

  u32 extracted = 0u;
  for (auto [entity, light] : world.View<const ecs::LightComponent>()) {
    if (!light.enabled || light.intensity <= 0.0f || light.range <= 0.0f) {
      continue;
    }
    if (light.type == rhi::LightType::DIRECTIONAL) {
      continue;
    }

    glm::mat4 world_mat{1.0f};
    (void)TryGetEntityWorldMatrix(world, entity, world_mat);
    const glm::vec3 world_pos = glm::vec3(world_mat[3]);

    if (light.type == rhi::LightType::POINT) {
      out_lights.push_back(GpuLight::Point(world_pos, light.range, light.color, light.intensity));
      ++extracted;
    } else if (light.type == rhi::LightType::SPOT) {
      const glm::vec3 forward =
          SafeNormalize(-glm::vec3(world_mat[2]), glm::vec3{0.0f, -1.0f, 0.0f});
      out_lights.push_back(GpuLight::Spot(world_pos, forward, light.range, light.color,
                                          light.intensity, light.inner_cone_angle,
                                          light.outer_cone_angle));
      ++extracted;
    }
  }

  return extracted;
}

bool EcsRenderSync::ExtractDirectionalSun(ecs::World &world, DirectionalSunDesc &out_sun) {
  for (auto [entity, light] : world.View<const ecs::LightComponent>()) {
    if (!light.enabled || light.type != rhi::LightType::DIRECTIONAL || light.intensity <= 0.0f) {
      continue;
    }

    glm::mat4 world_mat{1.0f};
    if (TryGetEntityWorldMatrix(world, entity, world_mat)) {
      /* Entity forward (-world_mat[2]) points in the direction light travels;
       * DirectionalSunDesc::direction points toward the sun (+world_mat[2]). */
      out_sun.direction = SafeNormalize(glm::vec3(world_mat[2]), out_sun.direction);
    }
    out_sun.color = light.color;
    out_sun.intensity = light.intensity;
    return true;
  }

  return false;
}

u32 EcsRenderSync::ExtractLightsAndSun(ecs::World &world, std::vector<GpuLight> &out_lights,
                                       DirectionalSunDesc &out_sun, bool clear_output) {
  if (clear_output) {
    out_lights.clear();
  }

  u32 extracted = 0u;
  bool sun_found = false;
  for (auto [entity, light] : world.View<const ecs::LightComponent>()) {
    if (!light.enabled || light.intensity <= 0.0f) {
      continue;
    }
    if (light.type == rhi::LightType::DIRECTIONAL) {
      if (!sun_found) {
        glm::mat4 world_mat{1.0f};
        if (TryGetEntityWorldMatrix(world, entity, world_mat)) {
          out_sun.direction = SafeNormalize(glm::vec3(world_mat[2]), out_sun.direction);
        }
        out_sun.color = light.color;
        out_sun.intensity = light.intensity;
        sun_found = true;
      }
      continue;
    }
    if (light.range <= 0.0f) {
      continue;
    }

    glm::mat4 world_mat{1.0f};
    (void)TryGetEntityWorldMatrix(world, entity, world_mat);
    const glm::vec3 world_pos = glm::vec3(world_mat[3]);

    if (light.type == rhi::LightType::POINT) {
      out_lights.push_back(GpuLight::Point(world_pos, light.range, light.color, light.intensity));
      ++extracted;
    } else if (light.type == rhi::LightType::SPOT) {
      const glm::vec3 forward =
          SafeNormalize(-glm::vec3(world_mat[2]), glm::vec3{0.0f, -1.0f, 0.0f});
      out_lights.push_back(GpuLight::Spot(world_pos, forward, light.range, light.color,
                                          light.intensity, light.inner_cone_angle,
                                          light.outer_cone_angle));
      ++extracted;
    }
  }

  return extracted;
}

bool EcsRenderSync::ExtractActiveCamera(ecs::World &world, f32 aspect,
                                        RenderCameraDesc &out_camera) {
  const ecs::Entity best_entity = GetPrimaryCameraEntity(world);
  if (best_entity == ecs::InvalidEntity) {
    return false;
  }
  const auto *best_cam = world.TryGetConst<ecs::CameraComponent>(best_entity);
  if (best_cam == nullptr) {
    return false;
  }

  const f32 safe_aspect = (aspect > 1e-4f) ? aspect : (16.0f / 9.0f);

  glm::mat4 world_mat{1.0f};
  if (TryGetEntityWorldMatrix(world, best_entity, world_mat)) {
    out_camera.position = glm::vec3(world_mat[3]);
    const f32 det = glm::determinant(world_mat);
    if (std::abs(det) > 1e-8f) {
      out_camera.view = glm::inverse(world_mat);
    } else {
      out_camera.view = best_cam->GetViewMatrix();
    }
  } else {
    out_camera.position = best_cam->position;
    out_camera.view = best_cam->GetViewMatrix();
  }

  out_camera.proj = best_cam->GetProjectionMatrix(safe_aspect);
  out_camera.fovy_rad = best_cam->fov;
  out_camera.near_z = best_cam->near_plane;
  out_camera.far_z = best_cam->far_plane;
  return true;
}

EcsSyncStats EcsRenderSync::SyncFrame(ecs::World &world, GpuScene &scene,
                                      std::vector<GpuLight> &out_lights, f32 aspect,
                                      EcsFrameInputs &out_frame, PrevTransformCache *prev_cache) {
  EcsSyncStats stats{};
  stats.renderables_submitted = SubmitRenderables(world, scene, true, prev_cache);
  stats.lights_extracted = ExtractLightsAndSun(world, out_lights, out_frame.sun, true);
  stats.camera_found = ExtractActiveCamera(world, aspect, out_frame.camera);
  out_frame.lights = std::span<const GpuLight>(out_lights);
  return stats;
}

} /* namespace mosaic::gfx_3d */
