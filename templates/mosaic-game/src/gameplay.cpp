#include "gameplay.hpp"

#include <memory>

#include <mosaic/physics/components.hpp>
#include <mosaic/physics/physics_events.hpp>
#include <mosaic/physics/scene.hpp>

using namespace mosaic;

namespace {

constexpr f32 kPlayerRadius = 0.45f;
constexpr f32 kPickupDistance = 0.45f; // Between the surface of the player and the coin's center.

// Turns the wanted direction into the velocity that the physics step moves the player with.
class MovePlayerSystem final : public ecs::System {
public:
  [[nodiscard]] ecs::SystemDescription Describe() const override {
    return {.name = "game.move_player",
            .phase = ecs::SystemPhase::PrePhysics,
            .reads = ecs::ComponentIds<Player>(),
            .writes = ecs::ComponentIds<ecs::CharacterControllerComponent>()};
  }

  void Execute(ecs::SystemContext &context) override {
    for (auto [entity, player, body] :
         context.world->View<const Player, ecs::CharacterControllerComponent>()) {
      (void)entity;
      body.velocity.x = player.move.x * player.speed;
      body.velocity.z = player.move.z * player.speed;
    }
  }
};

// Counts and removes every coin that the player has touched in this step.
class CollectCoinsSystem final : public ecs::System {
public:
  [[nodiscard]] ecs::SystemDescription Describe() const override {
    return {.name = "game.collect_coins",
            .phase = ecs::SystemPhase::PostPhysics,
            .reads = ecs::ComponentIds<Player, Coin>(),
            .read_resources = ecs::ResourceIds<physics::Scene>(),
            .write_resources = ecs::ResourceIds<Score>()};
  }

  void Execute(ecs::SystemContext &context) override {
    for (const physics::TriggerEvent &event :
         context.resources.Get<physics::Scene>().TriggerEvents()) {
      if (event.phase == physics::TriggerPhase::Enter &&
          context.world->Has<Coin>(event.trigger_entity) &&
          context.world->Has<Player>(event.other_entity)) {
        ++context.resources.Get<Score>().collected;
        context.commands.Destroy(event.trigger_entity);
      }
    }
  }
};

} // namespace

VoidResult RegisterGameplay(ecs::EcsRuntime &ecs) {
  MOSAIC_TRY(ecs.RegisterSystem(std::make_unique<MovePlayerSystem>()));
  return ecs.RegisterSystem(std::make_unique<CollectCoinsSystem>());
}

void AddArenaColliders(ecs::World &world, ecs::Entity floor, f32 half_size) {
  constexpr f32 kThickness = 0.5f;
  const f32 wall = half_size + kPlayerRadius + kThickness;
  world.Add<ecs::MeshColliderComponent>(
      floor, {.box_centers =
                  {{0, -kThickness, 0}, {wall, 1, 0}, {-wall, 1, 0}, {0, 1, wall}, {0, 1, -wall}},
              .box_half_extents = {{wall, kThickness, wall},
                                   {kThickness, 1, wall},
                                   {kThickness, 1, wall},
                                   {wall, 1, kThickness},
                                   {wall, 1, kThickness}}});
  world.Add<ecs::ColliderComponent>(floor, {.shape = ecs::ColliderShape::InMemory});
  world.Add<ecs::RigidbodyComponent>(floor, {.motion_type = ecs::MotionType::Static});
}

void AddPlayerBody(ecs::World &world, ecs::Entity player, f32 speed) {
  world.Add<Player>(player, {.speed = speed});
  world.Add<ecs::CharacterControllerComponent>(player,
                                               {.radius = kPlayerRadius, .half_height = 0.05f});
}

void AddCoinTrigger(ecs::World &world, ecs::Entity coin) {
  world.Add<Coin>(coin);
  world.Add<ecs::ColliderComponent>(
      coin, {.shape = ecs::ColliderShape::Sphere, .radius = kPickupDistance, .is_trigger = true});
  world.Add<ecs::RigidbodyComponent>(coin, {.motion_type = ecs::MotionType::Static});
}
