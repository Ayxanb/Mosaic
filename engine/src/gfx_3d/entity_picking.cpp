#include <mosaic/gfx_3d/entity_picking.hpp>

#include <algorithm>
#include <cmath>

#include "entity_matrix.hpp"

namespace mosaic::gfx_3d {

namespace {

[[nodiscard]] bool IsFiniteVec3(const glm::vec3 &v) noexcept {
  return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

[[nodiscard]] bool NormalizeRayDirection(const glm::vec3 &dir, glm::vec3 &out_unit) noexcept {
  const f32 len_sq = glm::dot(dir, dir);
  if (!std::isfinite(len_sq) || len_sq <= 1e-12f) {
    return false;
  }
  out_unit = dir * (1.0f / std::sqrt(len_sq));
  return IsFiniteVec3(out_unit);
}

} /* namespace */

Ray ScreenPointToRay(glm::vec2 mouse_px, glm::vec2 viewport_px, const glm::mat4 &inv_view_proj,
                     bool reverse_z) noexcept {
  if (!std::isfinite(mouse_px.x) || !std::isfinite(mouse_px.y) || !std::isfinite(viewport_px.x) ||
      !std::isfinite(viewport_px.y) || viewport_px.x <= 0.0f || viewport_px.y <= 0.0f) {
    return Ray{};
  }

  const f32 ndc_x = (2.0f * mouse_px.x) / viewport_px.x - 1.0f;
  const f32 ndc_y = 1.0f - (2.0f * mouse_px.y) / viewport_px.y;
  const f32 near_z = reverse_z ? 1.0f : 0.0f;
  const f32 far_z = reverse_z ? 0.0f : 1.0f;

  const glm::vec4 near_clip = inv_view_proj * glm::vec4{ndc_x, ndc_y, near_z, 1.0f};
  const glm::vec4 far_clip = inv_view_proj * glm::vec4{ndc_x, ndc_y, far_z, 1.0f};
  if (std::abs(near_clip.w) <= 1e-8f || std::abs(far_clip.w) <= 1e-8f) {
    return Ray{};
  }

  const glm::vec3 near_world = glm::vec3{near_clip} / near_clip.w;
  const glm::vec3 far_world = glm::vec3{far_clip} / far_clip.w;
  if (!IsFiniteVec3(near_world) || !IsFiniteVec3(far_world)) {
    return Ray{};
  }

  glm::vec3 unit_dir{0.0f, 0.0f, -1.0f};
  if (!NormalizeRayDirection(far_world - near_world, unit_dir)) {
    return Ray{.origin = near_world, .direction = glm::vec3{0.0f, 0.0f, -1.0f}};
  }
  return Ray{.origin = near_world, .direction = unit_dir};
}

std::optional<PickHit> PickNearest(const spatial::DynamicBvh &bvh, const Ray &ray,
                                   f32 max_dist) noexcept {
  glm::vec3 unit_dir{};
  if (!IsFiniteVec3(ray.origin) || !NormalizeRayDirection(ray.direction, unit_dir) ||
      std::isnan(max_dist) || max_dist < 0.0f) {
    return std::nullopt;
  }

  const std::optional<spatial::RayHit> hit = bvh.QueryRayClosest(ray.origin, unit_dir, max_dist);
  if (!hit) {
    return std::nullopt;
  }
  return PickHit{
      .id = hit->id,
      .distance = hit->distance,
      .point = ray.origin + unit_dir * hit->distance,
  };
}

std::vector<PickHit> PickAll(const spatial::DynamicBvh &bvh, const Ray &ray, f32 max_dist) {
  std::vector<PickHit> hits;
  glm::vec3 unit_dir{};
  if (!IsFiniteVec3(ray.origin) || !NormalizeRayDirection(ray.direction, unit_dir) ||
      std::isnan(max_dist) || max_dist < 0.0f) {
    return hits;
  }

  bvh.QueryRay(ray.origin, unit_dir, max_dist, [&](u64 id, f32 t) {
    hits.push_back(PickHit{
        .id = id,
        .distance = t,
        .point = ray.origin + unit_dir * t,
    });
  });

  std::sort(hits.begin(), hits.end(), [](const PickHit &a, const PickHit &b) noexcept {
    if (a.distance != b.distance) {
      return a.distance < b.distance;
    }
    return a.id < b.id;
  });
  return hits;
}

void EntityPicker::Rebuild(const ecs::World &world, const GpuScene &scene) {
  entries_.clear();
  bvh_.Clear();
  for (auto [entity, ref] : world.View<const ecs::RenderMeshRefComponent>()) {
    const GpuMesh *mesh = ref.visible && ref.material.IsValid() ? scene.GetMesh(ref.mesh) : nullptr;
    if (mesh == nullptr) {
      continue;
    }
    glm::mat4 model{1.0f};
    (void)TryGetEntityWorldMatrix(world, entity, model);
    const world::AABB local{.min = mesh->aabb_min, .max = mesh->aabb_max};
    const world::AABB bounds = local.Transform(model);
    if (!bounds.IsValid() || !IsFiniteVec3(bounds.min) || !IsFiniteVec3(bounds.max)) {
      continue;
    }

    Entry entry{.entity = entity, .layer_mask = ref.layer_mask, .box = bounds};
    /* An entity scaled flat has no inverse and is tested by its world-space box. */
    const f32 determinant = glm::determinant(glm::mat3(model));
    if (std::isnormal(determinant)) {
      entry.box = local;
      entry.to_box = glm::inverse(model);
    }
    bvh_.Insert(entries_.size(), bounds);
    entries_.push_back(entry);
  }
}

std::optional<EntityHit> EntityPicker::Pick(glm::vec2 viewport_uv, const RenderCameraDesc &camera,
                                            f32 max_distance, u32 layer_mask) const {
  if (!(viewport_uv.x >= 0.0f && viewport_uv.x <= 1.0f && viewport_uv.y >= 0.0f &&
        viewport_uv.y <= 1.0f)) {
    return std::nullopt;
  }
  const Ray ray =
      ScreenPointToRay(viewport_uv, glm::vec2{1.0f}, glm::inverse(camera.proj * camera.view));

  constexpr u64 kNone = ~u64{0};
  u64 nearest = kNone;
  u64 enclosing = kNone;
  f32 nearest_distance = max_distance;
  bvh_.QueryRay(ray.origin, ray.direction, max_distance, [&](u64 id, f32) -> f32 {
    const Entry &entry = entries_[id];
    /* The direction keeps its length in box space, so that distances stay in world units. */
    const glm::vec3 origin{entry.to_box * glm::vec4(ray.origin, 1.0f)};
    const glm::vec3 direction{entry.to_box * glm::vec4(ray.direction, 0.0f)};
    f32 distance = 0.0f;
    if ((entry.layer_mask & layer_mask) == 0u ||
        !spatial::detail::RayIntersectsAabb(origin, spatial::detail::InverseDirection(direction),
                                            nearest_distance, entry.box, distance)) {
      return nearest_distance;
    }
    if (distance <= 0.0f) {
      enclosing = std::min(enclosing, id);
    } else if (distance < nearest_distance || id < nearest) {
      nearest = id;
      nearest_distance = distance;
    }
    return nearest_distance;
  });

  if (nearest == kNone && enclosing == kNone) {
    return std::nullopt;
  }
  const bool outside = nearest != kNone;
  const f32 distance = outside ? nearest_distance : 0.0f;
  return EntityHit{.entity = entries_[outside ? nearest : enclosing].entity,
                   .hit_distance = distance,
                   .world_pos = ray.origin + ray.direction * distance};
}

} /* namespace mosaic::gfx_3d */
