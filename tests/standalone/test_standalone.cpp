#include <doctest.h>

#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>

#include <mosaic/app/app.hpp>
#include <mosaic/assets/assets.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/ecs_runtime.hpp>
#include <mosaic/standalone/standalone.hpp>
#include <mosaic/ui/app_view.hpp>

using namespace mosaic;

namespace {

/* What the modules of the test saw; hooks of a module are plain functions. */
struct Seen {
  int engine = 0;
  int project = 0;
  int stopped = 0;
  int steps = 0;
  bool engine_first = false;
  bool services = false;
  std::string value{};
  f32 height = 0.0f;
};
Seen seen;

struct CountSystem final : ecs::System {
  ecs::SystemDescription Describe() const override {
    return {.name = "test.count", .phase = ecs::SystemPhase::Update};
  }
  void Execute(ecs::SystemContext &context) override {
    ++seen.steps;
    for (auto [entity, transform] : context.world->View<const ecs::TransformComponent>()) {
      seen.height = transform.position.y;
    }
  }
};

[[nodiscard]] ModuleDesc EngineModule() {
  return {.id = "test.engine",
          .version = {1, 0, 0},
          .host_api = HostApiRange(),
          .load_order = 500,
          .activate = [](App &) -> VoidResult {
            ++seen.engine;
            return {};
          }};
}

[[nodiscard]] ModuleDesc ProjectModule() {
  return {.id = "test.project",
          .version = {1, 0, 0},
          .host_api = HostApiRange(),
          .activate = [](App &app) -> VoidResult {
            ++seen.project;
            seen.engine_first = seen.engine == 1;
            auto *runtime = app.Query<ecs::EcsRuntime>();
            auto *assets = app.Query<Assets>();
            seen.services = runtime != nullptr && assets != nullptr && app.Query<ui::AppView>();
            if (assets != nullptr) {
              if (const auto bytes = assets->ReadBytes("assets/value.txt")) {
                seen.value.assign(bytes->begin(), bytes->end());
              }
            }
            return runtime->RegisterSystem(std::make_unique<CountSystem>());
          },
          .deactivate = [](App &app) -> VoidResult {
            ++seen.stopped;
            app.Query<ecs::EcsRuntime>()->UnregisterModule(CurrentModuleId());
            return {};
          }};
}

struct Rig {
  std::filesystem::path root;
  std::array<ModuleDesc, 1> engine{EngineModule()};
  std::array<ModuleDesc, 1> project{ProjectModule()};

  Rig() {
    seen = {};
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    root = std::filesystem::temp_directory_path() / ("mosaic_standalone_" + std::to_string(stamp));
    Write("project/pack.json", R"({"id": "harbor", "version": "1.0.0"})");
    Write("project/assets/value.txt", "one");
    Write("project/assets/start.scene.json", R"({"schema_version": 1, "entities": [
        {"name": "Crate", "components": {"transform": {"position": [0, 7, 0]}}}]})");
  }
  Rig(const Rig &) = delete;
  Rig &operator=(const Rig &) = delete;
  ~Rig() {
    std::error_code ignored;
    std::filesystem::remove_all(root, ignored);
  }

  void Write(const std::string &name, std::string_view text) const {
    std::filesystem::create_directories((root / name).parent_path());
    std::ofstream(root / name, std::ios::binary) << text;
  }

  [[nodiscard]] int Run(std::string scene, const char *extra = "--headless") const {
    const auto content = root.u8string();
    const std::array<const char *, 6> argv{"test", "--headless",     "--max-frames",
                                           "4",    "--target-fps=0", extra};
    return standalone::Run({.title = "mosaic_standalone_test",
                            .content_directory = std::string(content.begin(), content.end()),
                            .startup_scene = std::move(scene),
                            .engine_modules = engine,
                            .modules = project},
                           static_cast<int>(argv.size()), argv.data());
  }
};

} /* namespace */

TEST_CASE("standalone: runs the systems of a project on its scene") {
  const Rig rig;
  CHECK(rig.Run("assets/start.scene.json") == 0);
  CHECK(seen.project == 1);
  CHECK(seen.stopped == 1);
  CHECK(seen.engine_first);
  CHECK(seen.services);
  CHECK(seen.steps > 0);
  CHECK(seen.value == "one");
  CHECK(seen.height == doctest::Approx(7.0f));
}

TEST_CASE("standalone: begins with an empty world without a scene") {
  const Rig rig;
  CHECK(rig.Run("") == 0);
  CHECK(seen.steps > 0);
  CHECK(seen.height == 0.0f);
}

TEST_CASE("standalone: an argument names another scene") {
  const Rig rig;
  CHECK(rig.Run("", "--scene=assets/start.scene.json") == 0);
  CHECK(seen.height == doctest::Approx(7.0f));
  CHECK(rig.Run("", "--scene") == 1);
}

TEST_CASE("standalone: mods are mounted over the project") {
  const Rig rig;
  rig.Write("mods/lanterns/pack.json",
            R"({"id": "lanterns", "version": "1.0.0", "deps": [{"id": "harbor"}]})");
  rig.Write("mods/lanterns/assets/value.txt", "three");
  CHECK(rig.Run("") == 0);
  CHECK(seen.value == "three");
}

TEST_CASE("standalone: what is missing ends the program with an error") {
  Rig rig;
  CHECK(rig.Run("assets/none.scene.json") == 1);
  CHECK(seen.stopped == seen.project);
  std::filesystem::remove(rig.root / "project/pack.json");
  CHECK(rig.Run("") == 1);
}
