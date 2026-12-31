#include <doctest/doctest.h>

#include <glm/geometric.hpp>

#include <mosaic/app/app.hpp>

#include "editor_core_fixture.hpp"
#include "modules/editor_rendering/environment.hpp"
#include "modules/editor_rendering/scene_sun.hpp"
#include "modules/editor_rendering/view_file.hpp"

namespace {

using namespace mosaic;
using namespace mosaic::editor;

TEST_CASE("the sun rises in the morning, peaks at noon and gives way to the moon") {
  const EnvironmentSettings morning = TimeOfDay(7.5f);
  const EnvironmentSettings noon = TimeOfDay(12.0f);
  const EnvironmentSettings night = TimeOfDay(23.0f);

  CHECK(noon.sun.azimuth_degrees == doctest::Approx(0.0f));
  CHECK(noon.sun.elevation_degrees == doctest::Approx(60.0f));
  CHECK(morning.sun.azimuth_degrees == doctest::Approx(-67.5f));
  CHECK(morning.sun.elevation_degrees < noon.sun.elevation_degrees);
  CHECK(morning.sun.intensity <= noon.sun.intensity);
  CHECK(night.sun.intensity < 1.0f);
  CHECK(night.sun.elevation_degrees > 0.0f);
  CHECK(night.zenith.b < noon.zenith.b);
  CHECK(TimeOfDay(40.0f).hour == 24.0f);
}

TEST_CASE("angles and direction of the sun agree") {
  const glm::vec2 angles = SunAngles(SunDirection(-112.0f, 31.0f));
  CHECK(angles.x == doctest::Approx(-112.0f));
  CHECK(angles.y == doctest::Approx(31.0f));
}

TEST_CASE("view settings read back what was written") {
  ViewSettings settings{};
  settings.render.shadows = false;
  settings.render.shadow_resolution = 2048u;
  settings.render.bloom_intensity = 0.2f;
  settings.render.anti_aliasing = gfx_3d::AntiAliasingMode::Msaa4x;
  settings.environment = TimeOfDay(17.5f);
  settings.environment.exposure = 1.5f;

  const auto read = ReadViewSettings(WriteViewSettings(settings));
  REQUIRE(read.has_value());
  CHECK(*read == settings);
}

TEST_CASE("view settings out of range are brought back, and bad text is refused") {
  const auto read = ReadViewSettings(R"({
    "render": { "shadow_resolution": 3000, "bloom_intensity": 9, "anti_aliasing": "smaa" },
    "environment": { "exposure": -1, "zenith": [2, 0] }
  })");
  REQUIRE(read.has_value());
  CHECK(read->render.shadow_resolution == RenderSettings{}.shadow_resolution);
  CHECK(read->render.bloom_intensity == 0.5f);
  CHECK(read->render.anti_aliasing == RenderSettings{}.anti_aliasing);
  CHECK(read->environment.exposure == 0.05f);
  CHECK(read->environment.zenith == EnvironmentSettings{}.zenith);
  CHECK_FALSE(ReadViewSettings("[1]").has_value());
  CHECK_FALSE(ReadViewSettings("{").has_value());
}

TEST_CASE("the sun of a scene is edited as one step that can be undone") {
  test::Editor scene;
  auto app = App::Create({.install_crash_handler = false, .log_to_console = false});
  REQUIRE(app.has_value());
  ViewSettings view{};
  REQUIRE(app->Provide(&scene.document));
  REQUIRE(app->Provide(&scene.directory));
  REQUIRE(app->Provide(&scene.selection));
  REQUIRE(app->Provide(&scene.undo));
  REQUIRE(app->Provide(&scene.types));
  REQUIRE(app->Provide(&view));

  // Without any light the view's own sun is edited, and nothing is recorded.
  CHECK(ReadSceneSun(*app).source == SceneSun::Source::View);
  REQUIRE(SetSceneSun(*app, TimeOfDay(12.0f).sun));
  CHECK(view.environment.sun == TimeOfDay(12.0f).sun);
  CHECK(scene.undo.Count() == 0u);

  const EditId id = scene.Create("Sun");
  ecs::LightComponent light{};
  light.type = rhi::LightType::DIRECTIONAL;
  light.intensity = 2.0f;
  scene.World().Add<ecs::LightComponent>(scene.At(id), light);
  const size_t before = scene.undo.Position();

  // Two edits, as a slider drag makes them, merge.
  REQUIRE(SetSceneSun(*app, TimeOfDay(9.0f).sun));
  REQUIRE(SetSceneSun(*app, TimeOfDay(15.0f).sun));
  CHECK(scene.undo.Position() == before + 1u);
  const SceneSun edited = ReadSceneSun(*app);
  CHECK(edited.source == SceneSun::Source::Entity);
  CHECK(edited.name == "Sun");
  CHECK(edited.settings.intensity == doctest::Approx(TimeOfDay(15.0f).sun.intensity));

  scene.Undo();
  CHECK(scene.World().Get<ecs::LightComponent>(scene.At(id)).intensity == 2.0f);
}

} // namespace
