#include <doctest.h>

#include <array>
#include <string_view>

#include <mosaic/app/app.hpp>
#include <mosaic/input/module.hpp>
#include <mosaic/modules/module.hpp>

TEST_SUITE("InputPlugin") {

  TEST_CASE("MakeInputModuleDesc returns valid descriptor and activates on "
            "App") {
    const mosaic::ModuleDesc desc = mosaic::input::MakeInputModuleDesc();
    CHECK(desc.id == "mosaic.input");
    CHECK(desc.activate != nullptr);
    CHECK(desc.deactivate != nullptr);

    mosaic::AppConfig cfg;
    cfg.worker_threads = 0u;
    cfg.serial_mode = true;

    auto app_res = mosaic::App::Create(cfg);
    REQUIRE(app_res.has_value());
    mosaic::App app = std::move(*app_res);

    const std::array<mosaic::ModuleDesc, 1> catalog = {desc};
    const std::array<std::string_view, 1> roots = {desc.id};
    auto plan_res = mosaic::ResolveModuleGraph(catalog, roots, mosaic::kHostApiVersion);
    REQUIRE(plan_res.has_value());

    mosaic::ModuleManager manager;
    REQUIRE(manager.Activate(app, *plan_res).has_value());
    CHECK(manager.ActiveModules().size() == 1u);
    CHECK(manager.ActiveModules()[0]->id == "mosaic.input");

    REQUIRE(manager.DeactivateAll(app).has_value());
    CHECK(manager.ActiveModules().empty());

    /* The pump system went with the module, so activating again succeeds. */
    REQUIRE(manager.Activate(app, *plan_res).has_value());
    REQUIRE(app.StepFixed(1.0 / 60.0).has_value());
    REQUIRE(manager.DeactivateAll(app).has_value());
    REQUIRE(app.Shutdown().has_value());
  }

} /* TEST_SUITE("InputPlugin") */
