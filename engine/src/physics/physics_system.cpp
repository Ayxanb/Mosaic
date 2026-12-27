#include <mosaic/ecs/components_core.hpp>
#include <mosaic/physics/components.hpp>
#include <mosaic/physics/physics_system.hpp>
#include <mosaic/physics/scene.hpp>

/* Scheduler adapter for an injected physics scene. */

namespace mosaic::physics {

ecs::SystemDescription PhysicsSystem::Describe() const {
  /* The Jolt world step genuinely requires exclusive execution: it reads and
     rewrites the rigid-body, collider, joint, character, interpolation, and
     transform tables in place. Declared here so the graph sees the true access
     span; exclusivity is what makes the (huge) span safe without per-table
     races. */
  return ecs::SystemDescription{
      .name = "mosaic.physics.step",
      .phase = ecs::SystemPhase::Physics,
      .domain = ecs::SystemDomain::Simulation,
      .reads = {ecs::ComponentIdFor<ecs::TransformComponent>(),
                ecs::ComponentIdFor<ecs::RigidbodyComponent>(),
                ecs::ComponentIdFor<ecs::ColliderComponent>(),
                ecs::ComponentIdFor<ecs::JointComponent>(),
                ecs::ComponentIdFor<ecs::MeshColliderComponent>(),
                ecs::ComponentIdFor<ecs::CharacterControllerComponent>(),
                ecs::ComponentIdFor<ecs::PhysicsInterpolationComponent>()},
      .writes = {ecs::ComponentIdFor<ecs::TransformComponent>(),
                 ecs::ComponentIdFor<ecs::RigidbodyComponent>(),
                 ecs::ComponentIdFor<ecs::ColliderComponent>(),
                 ecs::ComponentIdFor<ecs::MeshColliderComponent>(),
                 ecs::ComponentIdFor<ecs::CharacterControllerComponent>(),
                 ecs::ComponentIdFor<ecs::PhysicsInterpolationComponent>()},
      .read_resources = {},
      .write_resources = {ecs::ResourceIdFor<physics::Scene>()},
      .exclusive = true,
      .before = {},
      .after = {},
  };
}

void PhysicsSystem::Execute(ecs::SystemContext &ctx) {
  auto *scene = ctx.resources.TryGet<physics::Scene>();
  if (!scene)
    return;
  auto &world = *ctx.world;
  scene->StepFixed(world, ctx.dt, 1, ctx.deterministic);
}

} /* namespace mosaic::physics */
