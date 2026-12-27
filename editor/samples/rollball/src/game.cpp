#include <memory>
#include <string>

#include <mosaic/app/app.hpp>
#include <mosaic/ecs/ecs_runtime.hpp>
#include <mosaic/modules/hot_reload.hpp>
#include <mosaic/platform/input.hpp>
#include <mosaic/serialize/type_registry.hpp>
#include <mosaic/ecs/components_core.hpp>

struct Player {
  f32 speed = 4.0f;
  f32 half_size = 4.5f;
};

REFLECT_BEGIN(Player)
REFLECT_FIELD(speed)
REFLECT_FIELD(half_size)
REFLECT_END()

using namespace mosaic;

struct PlayerSystem final : ecs::System {
  ecs::SystemDescription Describe() const override {
    return {.name = "rollball.player",
            .reads = ecs::ComponentIds<Player>(),
            .writes = ecs::ComponentIds<ecs::TransformComponent>()};
  }

  void Execute(ecs::SystemContext &context) override {
    const auto held = [](input::Keys key) { return input::IsKeyHeldRaw(key) ? 1.0f : 0.0f; };
    glm::vec3 move(held(input::Keys::D) - held(input::Keys::A), 0.0f,
                   held(input::Keys::S) - held(input::Keys::W));

    // return early if there is no movement
    if (move.x == 0.0f && move.z == 0.0f)
      return;
    move = glm::normalize(move);

    for (auto [entity, transform, player] :
         context.world->View<ecs::TransformComponent, Player>()) {
      const glm::vec3 before = transform.position;
      transform.position += move * player.speed * context.dt;
      transform.position.x = glm::clamp(transform.position.x, -player.half_size, player.half_size);
      transform.position.z = glm::clamp(transform.position.z, -player.half_size, player.half_size);

      // Roll: turn about the axis across the travel direction, by distance / radius.
      const glm::vec3 travelled = transform.position - before;
      const f32 distance = glm::length(travelled);
      const f32 radius = 0.5f * transform.scale.x;
      if (distance > 0.0f && radius > 0.0f) {
        const glm::vec3 axis = glm::cross(glm::vec3(0.0f, 1.0f, 0.0f), travelled / distance);
        transform.rotation =
            glm::normalize(glm::angleAxis(distance / radius, axis) * transform.rotation);
      }
      transform.dirty = true;
    }
  }
};

u32 Revision() noexcept { return 1; }

VoidResult OnLoad(App &app, std::string_view) {
  MOSAIC_TRY(
      app.Query<serialize::TypeRegistry>()->Register<Player>("game.player", "Player", "Game"));
  return app.Query<ecs::EcsRuntime>()->RegisterSystem(std::make_unique<PlayerSystem>());
}

extern "C" MOSAIC_HOT_RELOAD_EXPORT mosaic::HotReloadEntry mosaic_hot_reload_query() noexcept {
  return {.abi_hash = mosaic::kToolchainAbiHash,
          .get_revision = &Revision,
          .on_load = &OnLoad,
          .on_unload = nullptr};
}