// Runs a project from the content that mosaic_add_game_content() puts beside the program, without a
// window, and rejects an SDK whose engine content or scene does not arrive.
#include <array>
#include <memory>

#include <mosaic/app/app.hpp>
#include <mosaic/assets/assets.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/ecs_runtime.hpp>
#include <mosaic/standalone/standalone.hpp>

namespace {

bool saw_engine = false;
bool saw_scene = false;

struct LookSystem final : mosaic::ecs::System {
  mosaic::ecs::SystemDescription Describe() const override { return {.name = "consumer.look"}; }
  void Execute(mosaic::ecs::SystemContext &context) override {
    for (auto [entity, transform] : context.world->View<const mosaic::ecs::TransformComponent>()) {
      saw_scene = transform.position.y == 2.0f;
    }
  }
};

mosaic::VoidResult Activate(mosaic::App &app) {
  saw_engine =
      app.Query<mosaic::Assets>()->Exists("assets/shaders/ui_quad.vertex.spv").value_or(false);
  return app.Query<mosaic::ecs::EcsRuntime>()->RegisterSystem(std::make_unique<LookSystem>());
}

mosaic::VoidResult Deactivate(mosaic::App &app) {
  app.Query<mosaic::ecs::EcsRuntime>()->UnregisterModule(mosaic::CurrentModuleId());
  return {};
}

} // namespace

int main() {
  const std::array modules{mosaic::ModuleDesc{.id = "consumer.look",
                                              .version = {1, 0, 0},
                                              .host_api = mosaic::HostApiRange(),
                                              .activate = &Activate,
                                              .deactivate = &Deactivate}};
  const std::array<const char *, 4> arguments{"consumer", "--headless", "--max-frames=4",
                                              "--target-fps=0"};
  const int code = mosaic::standalone::Run({.title = "Mosaic SDK consumer",
                                            .startup_scene = "assets/start.scene.json",
                                            .modules = modules},
                                           static_cast<int>(arguments.size()), arguments.data());
  if (code != 0) {
    return code;
  }
  return saw_engine && saw_scene ? 0 : 1;
}
