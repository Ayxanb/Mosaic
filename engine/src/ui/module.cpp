#include <mosaic/ui/module.hpp>

#include <mosaic/app/app.hpp>
#include <mosaic/core/module_id.hpp>
#include <mosaic/serialize/type_registry.hpp>
#include <mosaic/ui/components.hpp>
#include <mosaic/ui/app_view.hpp>

namespace mosaic::ui {

namespace {

[[nodiscard]] VoidResult RegisterComponents(serialize::TypeRegistry &types) {
  constexpr u32 kSaved = serialize::kCompSnapshot | serialize::kCompReflectSerialize;
  MOSAIC_TRY(types.Register<ecs::UIRectComponent>("ui_rect", "UI Rect", "UI", kSaved));
  MOSAIC_TRY(types.Register<ecs::TextComponent>("ui_text", "UI Text", "UI", kSaved));
  MOSAIC_TRY(types.Register<ecs::ButtonComponent>("ui_button", "UI Button", "UI", kSaved));
  MOSAIC_TRY(types.Register<ecs::PanelComponent>("ui_panel", "UI Panel", "UI", kSaved));
  MOSAIC_TRY(types.Register<ecs::UINodeComponent>("ui_node", "UI Node", "UI", kSaved));
  MOSAIC_TRY(types.Register<ecs::UISlotComponent>("ui_slot", "UI Slot", "UI", kSaved));
  MOSAIC_TRY(
      types.Register<ecs::UILayoutBoxComponent>("ui_layout_box", "UI Layout Box", "UI", kSaved));
  MOSAIC_TRY(types.Register<ecs::UICanvasComponent>("ui_canvas", "UI Canvas", "UI", kSaved));
  MOSAIC_TRY(types.Register<ecs::UIVerticalBoxComponent>("ui_vertical_box", "UI Vertical Box", "UI",
                                                         kSaved));
  MOSAIC_TRY(types.Register<ecs::UIHorizontalBoxComponent>("ui_horizontal_box", "UI Horizontal Box",
                                                           "UI", kSaved));
  MOSAIC_TRY(types.Register<ecs::UIGridBoxComponent>("ui_grid_box", "UI Grid Box", "UI", kSaved));
  MOSAIC_TRY(
      types.Register<ecs::UIScrollBoxComponent>("ui_scroll_box", "UI Scroll Box", "UI", kSaved));
  MOSAIC_TRY(
      types.Register<ecs::UIFocusableComponent>("ui_focusable", "UI Focusable", "UI", kSaved));
  MOSAIC_TRY(types.Register<ecs::UICheckboxComponent>("ui_checkbox", "UI Checkbox", "UI", kSaved));
  MOSAIC_TRY(types.Register<ecs::UISliderComponent>("ui_slider", "UI Slider", "UI", kSaved));
  MOSAIC_TRY(
      types.Register<ecs::UITextInputComponent>("ui_text_input", "UI Text Input", "UI", kSaved));
  return {};
}

VoidResult Deactivate(App &app) {
  if (auto *types = app.Query<serialize::TypeRegistry>()) {
    types->UnregisterModule(CurrentModuleId());
  }
  app.RemoveResource<AppView>();
  return {};
}

VoidResult Activate(App &app) {
  MOSAIC_TRY(app.EmplaceResource<AppView>());
  if (auto *types = app.Query<serialize::TypeRegistry>()) {
    if (auto registered = RegisterComponents(*types); !registered) {
      (void)Deactivate(app);
      return registered;
    }
  }
  return {};
}

} /* namespace */

ModuleDesc MakeUiModuleDesc() {
  return {.id = "mosaic.ui",
          .version = {1, 0, 0},
          .host_api = HostApiRange(),
          .deps = {},
          .conflicts = {},
          .load_order = 45,
          .activate = &Activate,
          .deactivate = &Deactivate};
}

} /* namespace mosaic::ui */
