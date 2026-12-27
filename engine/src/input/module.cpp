#include <mosaic/input/module.hpp>

#include <mosaic/app/app.hpp>
#include <mosaic/app/schedule.hpp>
#include <mosaic/input/actions.hpp>
#include <mosaic/modules/module.hpp>
#include <mosaic/platform/gamepad.hpp>

#include <string_view>

namespace {

mosaic::VoidResult PumpInput(mosaic::App &app) {
  /* RuntimeHost polls window events and rolls keyboard/mouse state over just
   * before the Input stage, so this runs once per frame on fresh state. */
  mosaic::input::UpdateGamepads();
  if (auto *actions = app.Query<mosaic::input::ActionMap>()) {
    const f32 dt = static_cast<f32>(app.LastDeltaSeconds());
    actions->UpdateActions(dt > 0.0f ? dt : 0.0f);
  }
  return {};
}

constexpr std::string_view kStage = "Input";
constexpr std::string_view kPumpSystem = "mosaic.input.pump";

mosaic::VoidResult ActivateInput(mosaic::App &app) {
  mosaic::Schedule &sched = app.MainSchedule();
  MOSAIC_TRY(mosaic::RegisterRealtimeStages(sched));
  MOSAIC_TRY(app.EmplaceResource<mosaic::input::ActionMap>());
  if (auto added = sched.AddSystem(kStage, kPumpSystem, &PumpInput); !added) {
    app.RemoveResource<mosaic::input::ActionMap>();
    return added;
  }
  return {};
}

mosaic::VoidResult DeactivateInput(mosaic::App &app) {
  mosaic::VoidResult removed = app.MainSchedule().RemoveSystem(kStage, kPumpSystem);
  app.RemoveResource<mosaic::input::ActionMap>();
  return removed;
}

} /* namespace */

namespace mosaic::input {

[[nodiscard]] MOSAIC_INPUT_API mosaic::ModuleDesc MakeInputModuleDesc() {
  return mosaic::ModuleDesc{
      .id = "mosaic.input",
      .version = mosaic::SemVer{1, 0, 0},
      .host_api = mosaic::HostApiRange(),
      .deps = {},
      .conflicts = {},
      .load_order = 10,
      .activate = &ActivateInput,
      .deactivate = &DeactivateInput,
  };
}

} /* namespace mosaic::input */
