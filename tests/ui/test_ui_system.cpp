#include <doctest.h>

#include <array>
#include <string>

#include <mosaic/ecs/world.hpp>
#include <mosaic/ui/components.hpp>
#include <mosaic/ui/layout.hpp>
#include <mosaic/ui/style_sheet.hpp>

using namespace mosaic;

namespace {

void LinkChildren(ecs::World &world, ecs::Entity parent, u32 parent_depth,
                  std::initializer_list<ecs::Entity> children) {
  auto &pnode = world.Has<ecs::UINodeComponent>(parent) ? world.Get<ecs::UINodeComponent>(parent)
                                                        : world.Add<ecs::UINodeComponent>(parent);
  pnode.depth = parent_depth;
  ecs::Entity prev = ecs::InvalidEntity;
  for (ecs::Entity c : children) {
    auto &cnode = world.Has<ecs::UINodeComponent>(c) ? world.Get<ecs::UINodeComponent>(c)
                                                     : world.Add<ecs::UINodeComponent>(c);
    cnode.parent = parent;
    cnode.depth = parent_depth + 1u;
    cnode.next_sibling = ecs::InvalidEntity;
    if (prev == ecs::InvalidEntity) {
      pnode.first_child = c;
    } else {
      world.Get<ecs::UINodeComponent>(prev).next_sibling = c;
    }
    prev = c;
  }
}

} /* namespace */

TEST_CASE("ui: 2-pass MeasureUI and ArrangeUI with nested VBox and HBox") {
  ecs::World world;

  const ecs::Entity root = world.Create();
  auto &cv = world.Add<ecs::UICanvasComponent>(root);
  cv.explicit_size = {400.0f, 200.0f};
  world.Add<ecs::UILayoutBoxComponent>(root);
  auto &vb = world.Add<ecs::UIVerticalBoxComponent>(root);
  vb.spacing = 10.0f;

  const ecs::Entity row = world.Create();
  world.Add<ecs::UILayoutBoxComponent>(row);
  auto &hb = world.Add<ecs::UIHorizontalBoxComponent>(row);
  hb.spacing = 8.0f;

  const ecs::Entity a = world.Create();
  auto &ab = world.Add<ecs::UILayoutBoxComponent>(a);
  ab.desired_size = {60.0f, 30.0f};

  const ecs::Entity b = world.Create();
  auto &bb = world.Add<ecs::UILayoutBoxComponent>(b);
  bb.desired_size = {90.0f, 40.0f};

  const ecs::Entity footer = world.Create();
  auto &fb = world.Add<ecs::UILayoutBoxComponent>(footer);
  fb.desired_size = {100.0f, 20.0f};
  auto &fslot = world.Add<ecs::UISlotComponent>(footer);
  fslot.fill_v = 1.0f;

  LinkChildren(world, root, 0u, {row, footer});
  LinkChildren(world, row, 1u, {a, b});

  ui::MeasureUI(world, {400.0f, 200.0f});
  // Row measures intrinsic children: width = 60 + 8 + 90 = 158, height = max(30, 40) = 40.
  CHECK(world.Get<ecs::UILayoutBoxComponent>(row).measured_size.x == doctest::Approx(158.0f));
  CHECK(world.Get<ecs::UILayoutBoxComponent>(row).measured_size.y == doctest::Approx(40.0f));

  ui::ArrangeUI(world, {400.0f, 200.0f});
  // Row takes measured height 40; footer fills remaining 200 - 40 - 10 = 150.
  const auto &row_box = world.Get<ecs::UILayoutBoxComponent>(row);
  const auto &footer_box = world.Get<ecs::UILayoutBoxComponent>(footer);
  CHECK(row_box.computed_size.y == doctest::Approx(40.0f));
  CHECK(footer_box.computed_pos.y == doctest::Approx(50.0f));
  CHECK(footer_box.computed_size.y == doctest::Approx(150.0f));

  const auto &a_box = world.Get<ecs::UILayoutBoxComponent>(a);
  const auto &b_box = world.Get<ecs::UILayoutBoxComponent>(b);
  CHECK(a_box.computed_pos.x == doctest::Approx(0.0f));
  CHECK(b_box.computed_pos.x == doctest::Approx(68.0f));
}

TEST_CASE("ui: UIGridBoxComponent lays out uniform multi-column cells") {
  ecs::World world;

  const ecs::Entity grid = world.Create();
  auto &cv = world.Add<ecs::UICanvasComponent>(grid);
  cv.explicit_size = {210.0f, 110.0f};
  world.Add<ecs::UILayoutBoxComponent>(grid);
  auto &gb = world.Add<ecs::UIGridBoxComponent>(grid);
  gb.columns = 2u;
  gb.h_spacing = 10.0f;
  gb.v_spacing = 10.0f;

  ecs::Entity cells[4];
  for (int i = 0; i < 4; ++i) {
    cells[i] = world.Create();
    world.Add<ecs::UILayoutBoxComponent>(cells[i]).desired_size = {50.0f, 30.0f};
  }
  LinkChildren(world, grid, 0u, {cells[0], cells[1], cells[2], cells[3]});

  ui::MeasureUI(world, {210.0f, 110.0f});
  ui::ArrangeUI(world, {210.0f, 110.0f});

  // Cell size: (210 - 10) / 2 = 100 wide, (110 - 10) / 2 = 50 tall.
  CHECK(world.Get<ecs::UILayoutBoxComponent>(cells[0]).computed_pos.x == doctest::Approx(0.0f));
  CHECK(world.Get<ecs::UILayoutBoxComponent>(cells[0]).computed_pos.y == doctest::Approx(0.0f));
  CHECK(world.Get<ecs::UILayoutBoxComponent>(cells[1]).computed_pos.x == doctest::Approx(110.0f));
  CHECK(world.Get<ecs::UILayoutBoxComponent>(cells[2]).computed_pos.y == doctest::Approx(60.0f));
  CHECK(world.Get<ecs::UILayoutBoxComponent>(cells[3]).computed_size.x == doctest::Approx(100.0f));
  CHECK(world.Get<ecs::UILayoutBoxComponent>(cells[3]).computed_size.y == doctest::Approx(50.0f));
}

TEST_CASE("ui: UIScrollBoxComponent scrolls on wheel and clamps to content bounds") {
  ecs::World world;

  const ecs::Entity scroller = world.Create();
  auto &cv = world.Add<ecs::UICanvasComponent>(scroller);
  cv.explicit_size = {200.0f, 100.0f};
  world.Add<ecs::UILayoutBoxComponent>(scroller);
  auto &sb = world.Add<ecs::UIScrollBoxComponent>(scroller);
  sb.wheel_step_px = 40.0f;

  const ecs::Entity c0 = world.Create();
  world.Add<ecs::UILayoutBoxComponent>(c0).desired_size = {200.0f, 120.0f};
  const ecs::Entity c1 = world.Create();
  world.Add<ecs::UILayoutBoxComponent>(c1).desired_size = {200.0f, 120.0f};
  LinkChildren(world, scroller, 0u, {c0, c1});

  ui::UIFrameInput in{};
  in.viewport_px = {200.0f, 100.0f};
  in.mouse_px = {50.0f, 50.0f};
  in.wheel_delta = -2; // scroll down by 80 px
  const auto res = ui::StepUI(world, in);

  CHECK(res.want_capture_mouse);
  CHECK(world.Get<ecs::UIScrollBoxComponent>(scroller).content_size.y == doctest::Approx(240.0f));
  CHECK(world.Get<ecs::UIScrollBoxComponent>(scroller).scroll_offset.y == doctest::Approx(80.0f));
  CHECK(world.Get<ecs::UILayoutBoxComponent>(c0).computed_pos.y == doctest::Approx(-80.0f));

  // Clamp at max_y = 240 - 100 = 140.
  in.wheel_delta = -10;
  (void)ui::StepUI(world, in);
  CHECK(world.Get<ecs::UIScrollBoxComponent>(scroller).scroll_offset.y == doctest::Approx(140.0f));
}

TEST_CASE("ui: UIStyleSheet Pack 0 tokens, extends, RFC 7396 merge patch, and ApplyToWorld") {
  ui::UIStyleSheet sheet;
  REQUIRE(sheet.Empty());

  const std::string base_json = R"json({
    "tokens": {
      "bg": "#102030FF",
      "accent": [0.25, 0.5, 0.75, 1.0],
      "btn_size": [140.0, 36.0]
    },
    "classes": {
      "base_panel": {
        "bg_color": "$bg",
        "border": 2.0
      },
      "primary_button": {
        "extends": "base_panel",
        "normal_color": "$accent",
        "size_px": "$btn_size",
        "font_size": 16.0
      }
    }
  })json";
  REQUIRE(sheet.LoadJson(base_json).has_value());

  const auto r1 = sheet.ResolveClass("primary_button");
  REQUIRE(r1.has_value());
  REQUIRE(r1->bg_color.has_value());
  CHECK(r1->bg_color->x == doctest::Approx(16.0f / 255.0f));
  REQUIRE(r1->border.has_value());
  CHECK(*r1->border == doctest::Approx(2.0f));
  REQUIRE(r1->normal_color.has_value());
  CHECK(r1->normal_color->y == doctest::Approx(0.5f));

  // Apply RFC 7396 merge patch: override accent token and delete border from base_panel.
  const std::string patch_json = R"json({
    "tokens": {
      "accent": [1.0, 0.0, 0.0, 1.0]
    },
    "classes": {
      "base_panel": {
        "border": null
      }
    }
  })json";
  REQUIRE(sheet.ApplyMergePatch(patch_json).has_value());

  const auto r2 = sheet.ResolveClass("primary_button");
  REQUIRE(r2.has_value());
  CHECK_FALSE(r2->border.has_value());
  REQUIRE(r2->normal_color.has_value());
  CHECK(r2->normal_color->x == doctest::Approx(1.0f));

  ecs::World world;
  const ecs::Entity btn_ent = world.Create();
  auto &btn = world.Add<ecs::ButtonComponent>(btn_ent);
  btn.style_class = "primary_button";
  btn.font_size = 24.0f; // explicit override preserved when overwrite_explicit = false

  CHECK(sheet.ApplyToWorld(world, false) == 1u);
  CHECK(btn.normal_color.x == doctest::Approx(1.0f));
  CHECK(btn.size_px.x == doctest::Approx(140.0f));
  CHECK(btn.font_size == doctest::Approx(24.0f));

  CHECK(sheet.ApplyToWorld(world, true) == 1u);
  CHECK(btn.font_size == doctest::Approx(16.0f));
}

TEST_CASE("ui: focus traversal, Checkbox, Slider, and UTF-8 + IME TextInput") {
  ecs::World world;

  const ecs::Entity cb_ent = world.Create();
  auto &cb = world.Add<ecs::UICheckboxComponent>(cb_ent);
  cb.position = {10.0f, 10.0f};
  cb.size_px = {24.0f, 24.0f};
  world.Add<ecs::UIFocusableComponent>(cb_ent).tab_index = 1;

  const ecs::Entity sl_ent = world.Create();
  auto &sl = world.Add<ecs::UISliderComponent>(sl_ent);
  sl.position = {10.0f, 50.0f};
  sl.size_px = {100.0f, 20.0f};
  sl.min_value = 0.0f;
  sl.max_value = 10.0f;
  sl.step = 2.5f;
  world.Add<ecs::UIFocusableComponent>(sl_ent).tab_index = 2;

  const ecs::Entity ti_ent = world.Create();
  auto &ti = world.Add<ecs::UITextInputComponent>(ti_ent);
  ti.position = {10.0f, 90.0f};
  ti.size_px = {200.0f, 30.0f};
  world.Add<ecs::UIFocusableComponent>(ti_ent).tab_index = 3;

  // Tab focuses cb_ent; Space toggles it.
  const std::array<input::RawKeyEvent, 2> tab_space = {{
      {input::Keys::Tab, true, false},
      {input::Keys::Space, true, false},
  }};
  ui::UIFrameInput in{};
  in.viewport_px = {400.0f, 300.0f};
  in.key_events = tab_space;
  auto res = ui::StepUI(world, in);
  CHECK(res.focused_entity == cb_ent);
  CHECK(res.toggled_count == 1u);
  CHECK(world.Get<ecs::UICheckboxComponent>(cb_ent).checked);

  // Drag slider at x = 60 -> t = 0.5 -> value = 5.0 (snapped to step 2.5).
  in = {};
  in.viewport_px = {400.0f, 300.0f};
  in.mouse_px = {60.0f, 60.0f};
  in.mouse_down = true;
  res = ui::StepUI(world, in);
  CHECK(res.focused_entity == sl_ent);
  CHECK(res.slider_changed_count == 1u);
  CHECK(world.Get<ecs::UISliderComponent>(sl_ent).value == doctest::Approx(5.0f));

  // Tab to text input, type ASCII + multi-byte UTF-8 (U+041F Cyrillic Pe), plus active IME.
  const std::array<input::RawKeyEvent, 1> tab_key = {{{input::Keys::Tab, true, false}}};
  const std::array<u32, 3> cps = {static_cast<u32>('A'), 0x041Fu, static_cast<u32>('!')};
  input::TextComposition ime{"kan", 0, 3, true};
  in = {};
  in.viewport_px = {400.0f, 300.0f};
  in.key_events = tab_key;
  in.text_codepoints = cps;
  in.composition = &ime;
  res = ui::StepUI(world, in);
  CHECK(res.focused_entity == ti_ent);
  CHECK(res.text_changed_count == 1u);
  CHECK(world.Get<ecs::UITextInputComponent>(ti_ent).text == "A\xD0\x9F!");
  CHECK(world.Get<ecs::UITextInputComponent>(ti_ent).composing);
  CHECK(world.Get<ecs::UITextInputComponent>(ti_ent).composition_text == "kan");

  // Backspace deletes '!', Backspace again deletes whole 2-byte U+041F, Enter submits.
  const std::array<input::RawKeyEvent, 3> edit_keys = {{
      {input::Keys::Backspace, true, false},
      {input::Keys::Backspace, true, false},
      {input::Keys::Enter, true, false},
  }};
  in = {};
  in.viewport_px = {400.0f, 300.0f};
  in.key_events = edit_keys;
  res = ui::StepUI(world, in);
  CHECK(world.Get<ecs::UITextInputComponent>(ti_ent).text == "A");
  CHECK(res.text_submitted_count == 1u);
  CHECK(world.Get<ecs::UITextInputComponent>(ti_ent).submitted);
}

TEST_CASE("ui: arrow keys and gamepad steps move focus by position and use the widget") {
  ecs::World world;
  const auto add_button = [&](glm::vec2 position) {
    const ecs::Entity entity = world.Create();
    auto &button = world.Add<ecs::ButtonComponent>(entity);
    button.position = position;
    button.size_px = {80.0f, 20.0f};
    world.Add<ecs::UIFocusableComponent>(entity);
    return entity;
  };
  /* Created out of order, so that position and not creation decides. */
  const ecs::Entity bottom = add_button({10.0f, 100.0f});
  const ecs::Entity top = add_button({10.0f, 10.0f});
  const ecs::Entity right = add_button({200.0f, 10.0f});
  const ecs::Entity slider = world.Create();
  auto &value = world.Add<ecs::UISliderComponent>(slider);
  value.position = {10.0f, 50.0f};
  value.size_px = {80.0f, 20.0f};
  value.step = 0.25f;
  world.Add<ecs::UIFocusableComponent>(slider);

  const auto step = [&](ui::UINavigation navigate) {
    return ui::StepUI(
        world,
        {.viewport_px = {400.0f, 300.0f}, .mouse_px = {399.0f, 299.0f}, .navigate = navigate});
  };
  using enum ui::UINavigation;
  CHECK(step(Up).focused_entity == bottom); /* Nothing had focus: the first in tab order. */
  CHECK(step(Up).focused_entity == slider);
  const auto moved = step(Right);
  CHECK(moved.focused_entity == slider);
  CHECK(moved.slider_changed_count == 1u);
  CHECK(world.Get<ecs::UISliderComponent>(slider).value == doctest::Approx(0.25f));
  CHECK(step(Up).focused_entity == top);
  CHECK(step(Up).focused_entity == top); /* Nothing further up. */
  CHECK(step(Right).focused_entity == right);
  CHECK(step(Left).focused_entity == top);
  const auto clicked = step(Activate);
  CHECK(clicked.clicked_count == 1u);
  CHECK(clicked.last_clicked == top);
  CHECK(step(None).clicked_count == 0u);

  const std::array<input::RawKeyEvent, 1> down = {{{input::Keys::Down, true, false}}};
  CHECK(ui::StepUI(world, {.viewport_px = {400.0f, 300.0f}, .key_events = down}).focused_entity ==
        slider);
}

TEST_CASE("ui: only the topmost control under the pointer reacts") {
  ecs::World world;
  const auto add_button = [&](i32 layer) {
    const ecs::Entity e = world.Create();
    world.Add<ecs::ButtonComponent>(
        e, ecs::ButtonComponent{.size_px = {50.0f, 50.0f}, .layer = layer});
    world.Add<ecs::UIFocusableComponent>(e);
    return e;
  };
  const ecs::Entity above = add_button(3);
  const ecs::Entity below = add_button(1);

  ui::UIFrameInput in{.viewport_px = {200.0f, 200.0f}, .mouse_px = {20.0f, 20.0f}};
  in.mouse_down = true;
  CHECK(ui::StepUI(world, in).focused_entity == above);
  CHECK_FALSE(world.Get<ecs::ButtonComponent>(below).hovered);
  in.mouse_down = false;
  const ui::UIFrameResult released = ui::StepUI(world, in);
  CHECK(released.clicked_count == 1u);
  CHECK(released.last_clicked == above);

  /* A checkbox is drawn over a button of its layer. */
  const ecs::Entity box = world.Create();
  world.Add<ecs::UICheckboxComponent>(
      box, ecs::UICheckboxComponent{.size_px = {50.0f, 50.0f}, .layer = 3});
  (void)ui::StepUI(world, in);
  CHECK(world.Get<ecs::UICheckboxComponent>(box).hovered);
  CHECK_FALSE(world.Get<ecs::ButtonComponent>(above).hovered);

  /* An inactive control is not drawn and covers nothing. */
  world.Get<ecs::UICheckboxComponent>(box).active = false;
  (void)ui::StepUI(world, in);
  CHECK(world.Get<ecs::ButtonComponent>(above).hovered);
}

TEST_CASE("ui: a control that is scrolled out of its box cannot be clicked") {
  ecs::World world;
  const ecs::Entity scroller = world.Create();
  world.Add<ecs::UICanvasComponent>(scroller).explicit_size = {200.0f, 100.0f};
  world.Add<ecs::UILayoutBoxComponent>(scroller);
  world.Add<ecs::UIScrollBoxComponent>(scroller);
  const ecs::Entity shown = world.Create();
  const ecs::Entity hidden = world.Create();
  for (const ecs::Entity e : {shown, hidden}) {
    world.Add<ecs::ButtonComponent>(e);
    world.Add<ecs::UILayoutBoxComponent>(e).desired_size = {200.0f, 90.0f};
  }
  LinkChildren(world, scroller, 0u, {shown, hidden});

  const auto clicks_at = [&](f32 y) {
    ui::UIFrameInput in{.viewport_px = {200.0f, 300.0f}, .mouse_px = {50.0f, y}};
    in.mouse_down = true;
    (void)ui::StepUI(world, in);
    in.mouse_down = false;
    return ui::StepUI(world, in).last_clicked;
  };
  CHECK(clicks_at(50.0f) == shown);
  CHECK(clicks_at(95.0f) == hidden);
  CHECK(clicks_at(150.0f) == ecs::InvalidEntity);
}

TEST_CASE("ui: a pressed button clicks when the pointer comes back before the release") {
  ecs::World world;
  const ecs::Entity button = world.Create();
  world.Add<ecs::ButtonComponent>(button, ecs::ButtonComponent{.size_px = {50.0f, 50.0f}});
  const auto step = [&](f32 x, bool down) {
    return ui::StepUI(
        world, {.viewport_px = {200.0f, 200.0f}, .mouse_px = {x, 20.0f}, .mouse_down = down});
  };

  (void)step(20.0f, true);
  CHECK(step(120.0f, true).want_capture_mouse);
  (void)step(20.0f, true);
  CHECK(step(20.0f, false).clicked_count == 1u);

  (void)step(20.0f, true);
  (void)step(120.0f, true);
  CHECK(step(120.0f, false).clicked_count == 0u);
  CHECK(step(20.0f, false).clicked_count == 0u);
}
