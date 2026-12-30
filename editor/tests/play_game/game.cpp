// A small game library. PLAY_GAME_REVISION tells its builds apart: the second has one field more,
// and the third refuses to load.
#include <memory>
#include <string>
#include <string_view>

#include <mosaic/app/app.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/ecs_runtime.hpp>
#include <mosaic/modules/hot_reload.hpp>
#include <mosaic/serialize/type_registry.hpp>

struct Spinner {
  f32 speed = 2.0f;
  i32 turns = 0;
#if PLAY_GAME_REVISION >= 2
  i32 extra = 7;
#endif
};

MOSAIC_REFLECT_BEGIN(Spinner)
MOSAIC_REFLECT_FIELD(speed)
MOSAIC_REFLECT_FIELD(turns)
#if PLAY_GAME_REVISION >= 2
MOSAIC_REFLECT_FIELD(extra)
#endif
MOSAIC_REFLECT_END()

namespace {

using namespace mosaic;

struct SpinSystem final : ecs::System {
  ecs::SystemDescription Describe() const override {
    return {.name = "play_game.spin", .writes = ecs::ComponentIds<Spinner>()};
  }
  void Execute(ecs::SystemContext &context) override {
    for (auto [entity, spinner] : context.world->View<Spinner>()) {
      spinner.turns += PLAY_GAME_REVISION;
    }
  }
};

u32 Revision() noexcept { return PLAY_GAME_REVISION; }

VoidResult OnLoad(App &app, std::string_view) {
#if PLAY_GAME_REVISION == 3
  (void)app;
  return std::unexpected(Error{ErrorCategory::InvalidArgument, "this build does not load"});
#else
  MOSAIC_TRY(
      app.Query<serialize::TypeRegistry>()->Register<Spinner>("game.spinner", "Spinner", "Game"));
  return app.Query<ecs::EcsRuntime>()->RegisterSystem(std::make_unique<SpinSystem>());
#endif
}

} // namespace

extern "C" MOSAIC_HOT_RELOAD_EXPORT mosaic::HotReloadEntry mosaic_hot_reload_query() noexcept {
  return {.abi_hash = mosaic::kToolchainAbiHash,
          .get_revision = &Revision,
          .on_load = &OnLoad,
          .on_unload = nullptr};
}
