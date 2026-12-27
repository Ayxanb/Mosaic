/* The server's game rules as a hot-reloadable module. Change them and rebuild this target while the
   server runs: the new rules take over and the world stays. */

#include <cmath>
#include <memory>
#include <string_view>

#include <mosaic/app/app.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/ecs_runtime.hpp>
#include <mosaic/modules/hot_reload.hpp>

#include "components.hpp"

namespace {

using namespace mosaic;

constexpr f32 kArenaHalfExtent = 20.0f;

/* Movers leaving the arena turn back. */
struct ArenaBounds final : ecs::System {
  ecs::SystemDescription Describe() const override {
    return {.name = "server.arena_bounds",
            .reads = ecs::ComponentIds<ecs::TransformComponent>(),
            .writes = ecs::ComponentIds<server::Velocity>()};
  }
  void Execute(ecs::SystemContext &context) override {
    for (auto [entity, transform, velocity] :
         context.world->View<const ecs::TransformComponent, server::Velocity>()) {
      for (const int axis : {0, 2}) {
        const f32 position = transform.position[axis];
        if (std::abs(position) > kArenaHalfExtent && position * velocity.value[axis] > 0.0f)
          velocity.value[axis] = -velocity.value[axis];
      }
    }
  }
};

u32 Revision() noexcept { return 1u; }

VoidResult OnLoad(App &app, std::string_view) {
  return app.Query<ecs::EcsRuntime>()->RegisterSystem(std::make_unique<ArenaBounds>());
}

} /* namespace */

extern "C" MOSAIC_HOT_RELOAD_EXPORT mosaic::HotReloadEntry mosaic_hot_reload_query() noexcept {
  return {.abi_hash = mosaic::kToolchainAbiHash,
          .get_revision = &Revision,
          .on_load = &OnLoad,
          .on_unload = nullptr};
}
