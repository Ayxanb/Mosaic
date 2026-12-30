#include <doctest.h>

#include <mosaic/app/app.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/platform/input.hpp>
#include <mosaic/serialize/type_registry.hpp>
#include <mosaic/ui/components.hpp>
#include <mosaic/ui/app_view.hpp>
#include <mosaic/ui/module.hpp>

using namespace mosaic;

namespace {

/* One frame of input: rolls the state over first, as the runtime host does. */
void Frame(bool left) {
  input::Update();
  if (input::IsButtonHeldRaw(input::Buttons::Left) != left) {
    input::internal::ProcessButton(input::Buttons::Left, left);
  }
}

struct Rig {
  ecs::World world;
  ui::AppView view;
  ecs::Entity button = world.Create();
  ecs::Entity slider = world.Create();

  Rig() {
    input::internal::ResetState();
    world.Add<ecs::ButtonComponent>(
        button, ecs::ButtonComponent{.position = {10.0f, 10.0f}, .size_px = {40.0f, 20.0f}});
    world.Add<ecs::UISliderComponent>(
        slider, ecs::UISliderComponent{.position = {100.0f, 100.0f}, .size_px = {100.0f, 20.0f}});
  }
  Rig(const Rig &) = delete;
  Rig &operator=(const Rig &) = delete;
  ~Rig() { input::internal::ResetState(); }

  void Step(glm::vec2 mouse, bool left, bool reaches = true) {
    Frame(left);
    ui::StepAppView(world, view,
                    {.size_px = {200.0f, 200.0f}, .mouse_px = mouse, .mouse = reaches});
  }
};

} /* namespace */

TEST_CASE("app view: a click on a button is reported in one frame") {
  Rig rig;
  rig.Step({20.0f, 20.0f}, false);
  CHECK(rig.view.size_px == glm::vec2(200.0f));
  CHECK(rig.view.mouse_px == glm::vec2(20.0f));
  CHECK(rig.view.mouse_inside);
  CHECK(rig.view.ui.want_capture_mouse);
  rig.Step({20.0f, 20.0f}, true);
  CHECK(rig.view.mouse_held);
  CHECK(rig.view.ui.clicked_count == 0u);
  rig.Step({20.0f, 20.0f}, false);
  CHECK(rig.view.ui.clicked_count == 1u);
  CHECK(rig.view.ui.last_clicked == rig.button);
  rig.Step({20.0f, 20.0f}, false);
  CHECK(rig.view.ui.clicked_count == 0u);
}

TEST_CASE("app view: input that does not reach the world does nothing in it") {
  Rig rig;
  for (const bool left : {false, true, false}) {
    rig.Step({20.0f, 20.0f}, left, false);
    CHECK_FALSE(rig.view.mouse_inside);
    CHECK_FALSE(rig.view.mouse_held);
    CHECK(rig.view.ui.clicked_count == 0u);
    CHECK_FALSE(rig.view.ui.want_capture_mouse);
  }
  /* A button that went down elsewhere does not click where it comes up. */
  rig.Step({-20.0f, 20.0f}, false);
  rig.Step({-20.0f, 20.0f}, true);
  rig.Step({20.0f, 20.0f}, true);
  rig.Step({20.0f, 20.0f}, false);
  CHECK(rig.view.ui.clicked_count == 0u);
}

TEST_CASE("app view: a slider follows the pointer past the edge of the picture") {
  Rig rig;
  rig.Step({150.0f, 110.0f}, false);
  rig.Step({150.0f, 110.0f}, true);
  CHECK(rig.world.Get<ecs::UISliderComponent>(rig.slider).value == doctest::Approx(0.5f));
  rig.Step({400.0f, 110.0f}, true, false);
  CHECK_FALSE(rig.view.mouse_inside);
  CHECK(rig.view.mouse_held);
  CHECK(rig.world.Get<ecs::UISliderComponent>(rig.slider).value == doctest::Approx(1.0f));
}

TEST_CASE("app view: a world that is not shown has an empty view") {
  Rig rig;
  rig.Step({20.0f, 20.0f}, false);
  ui::StepAppView(rig.world, rig.view, {});
  CHECK(rig.view.size_px == glm::vec2(0.0f));
  CHECK_FALSE(rig.view.mouse_inside);
  CHECK_FALSE(rig.view.ui.want_capture_mouse);
}

TEST_CASE("app view: the ui module provides the view and registers the widgets") {
  auto app = App::Create({.app_name = "mosaic_ui_module_test"});
  REQUIRE(app.has_value());
  const ModuleDesc module = ui::MakeUiModuleDesc();
  auto types = app->EmplaceResource<serialize::TypeRegistry>();
  REQUIRE(types.has_value());
  REQUIRE(module.activate(*app).has_value());
  CHECK(app->Query<ui::AppView>() != nullptr);
  CHECK((*types)->Find("ui_button") != nullptr);
  REQUIRE(module.deactivate(*app).has_value());
  CHECK(app->Query<ui::AppView>() == nullptr);
}
