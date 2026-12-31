#include <mosaic/anim_physics/ground.hpp>

#include <mosaic/anim_physics/ragdoll.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/hierarchy_cache.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/physics/components.hpp>
#include <mosaic/physics/scene.hpp>

#include <algorithm>
#include <array>
#include <span>

namespace mosaic::anim_physics {

namespace {

constexpr f32 kInside = 1e-3f; /* metres: a hit this near means that the ray began in the shape */

/* The first entity with one of Ts, from `entity` upwards. */
template <typename... Ts>
ecs::Entity FindUpwards(const ecs::World &world, ecs::Entity entity) noexcept {
  for (u32 depth = 0u; depth < ecs::HierarchyCache::MAX_DEPTH && world.IsValid(entity); ++depth) {
    if ((world.Has<Ts>(entity) || ...))
      return entity;
    const auto *node = world.TryGetConst<ecs::HierarchyComponent>(entity);
    entity = node ? node->parent : ecs::InvalidEntity;
  }
  return ecs::InvalidEntity;
}

bool CastBelowFoot(const void *scene, const ecs::World &world, ecs::Entity character,
                   const glm::vec3 &origin, f32 distance, animation::GroundHit &hit) {
  const auto *controller = world.TryGetConst<ecs::CharacterControllerComponent>(
      FindUpwards<ecs::CharacterControllerComponent>(world, character));
  return (controller == nullptr || controller->grounded) &&
         CastToGround(*static_cast<const physics::Scene *>(scene), world, character, origin,
                      distance, hit);
}

} /* namespace */

bool CastToGround(const physics::Scene &scene, const ecs::World &world, ecs::Entity character,
                  const glm::vec3 &origin, f32 distance, animation::GroundHit &hit) {
  const physics::QueryFilter filter{
      .ignore_entity = FindUpwards<ecs::CharacterControllerComponent, ecs::RigidbodyComponent>(
          world, character)};
  std::array<physics::RayHit, 64> hits;
  /* A few hits are enough unless the ray passes through a heap of ragdolls. */
  for (const u32 capacity : {8u, static_cast<u32>(hits.size())}) {
    const u32 count = scene.RayCastAll(origin, {0.0f, -1.0f, 0.0f}, distance,
                                       std::span(hits).first(capacity), filter);
    const auto end = hits.begin() + count;
    const auto ground = std::find_if(hits.begin(), end, [&](const physics::RayHit &candidate) {
      return candidate.distance > kInside &&
             !world.Has<ecs::RagdollPartComponent>(candidate.entity);
    });
    if (ground != end) {
      hit = {.point = ground->point,
             .normal = ground->normal,
             .velocity = scene.LinearVelocity(world, ground->entity)};
      if (const auto *body = world.TryGetConst<ecs::TransformComponent>(ground->entity))
        hit.velocity += glm::cross(scene.AngularVelocity(world, ground->entity),
                                   ground->point - body->position);
      return true;
    }
    if (count < capacity)
      break;
  }
  return false;
}

animation::GroundQuery MakeGroundQuery(const physics::Scene &scene) {
  return {.cast = &CastBelowFoot, .context = &scene};
}

} /* namespace mosaic::anim_physics */
