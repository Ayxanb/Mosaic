#include <doctest.h>

#include <mosaic/base/json.hpp>
#include <mosaic/input/actions.hpp>
#include <mosaic/platform/input.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>

using namespace mosaic;
using input::Keys;

namespace {

/* One engine frame: snapshot current->previous, apply key events, sample. */
void Frame(input::ActionMap &actions, std::initializer_list<std::pair<Keys, bool>> events = {}) {
  input::Update();
  for (const auto &[key, pressed] : events)
    input::internal::ProcessKey(key, pressed);
  actions.UpdateActions();
}

} /* namespace */

TEST_CASE("InputActions: register is idempotent, ids are stable") {
  input::ActionMap actions;
  const u32 jump = actions.RegisterAction("test_jump");
  const u32 jump2 = actions.RegisterAction("test_jump");
  CHECK(jump != input::kInvalidId);
  CHECK(jump == jump2);
  CHECK(actions.FindAction("test_jump") == jump);
  CHECK(actions.FindAction("test_never_registered") == input::kInvalidId);

  const u32 ax = actions.RegisterAxis("test_axis");
  const u32 ax2 = actions.RegisterAxis("test_axis");
  CHECK(ax == ax2);
  CHECK(actions.FindAxis("test_axis") == ax);
}

TEST_CASE("InputActions: Down/Pressed/Released edges") {
  input::ActionMap actions;
  input::internal::ResetState();

  const u32 fire = actions.RegisterAction("test_fire");
  actions.BindKey(fire, Keys::F);

  Frame(actions); /* idle baseline */
  CHECK_FALSE(actions.ActionDown(fire));
  CHECK_FALSE(actions.ActionPressed(fire));
  CHECK_FALSE(actions.ActionReleased(fire));

  Frame(actions, {{Keys::F, true}}); /* key goes down this frame */
  CHECK(actions.ActionDown(fire));
  CHECK(actions.ActionPressed(fire));
  CHECK_FALSE(actions.ActionReleased(fire));

  Frame(actions); /* still held */
  CHECK(actions.ActionDown(fire));
  CHECK_FALSE(actions.ActionPressed(fire)); /* edge only on first frame */
  CHECK_FALSE(actions.ActionReleased(fire));

  Frame(actions, {{Keys::F, false}}); /* released this frame */
  CHECK_FALSE(actions.ActionDown(fire));
  CHECK_FALSE(actions.ActionPressed(fire));
  CHECK(actions.ActionReleased(fire));

  Frame(actions); /* idle again */
  CHECK_FALSE(actions.ActionReleased(fire));
}

TEST_CASE("InputActions: axis key pair gives -1/0/+1") {
  input::ActionMap actions;
  input::internal::ResetState();

  const u32 move = actions.RegisterAxis("test_move");
  actions.BindAxisKeys(move, Keys::D, Keys::A);

  Frame(actions);
  CHECK(actions.AxisValue(move) == doctest::Approx(0.0f));

  Frame(actions, {{Keys::D, true}}); /* positive key */
  CHECK(actions.AxisValue(move) == doctest::Approx(1.0f));

  Frame(actions, {{Keys::A, true}}); /* both held -> cancel out */
  CHECK(actions.AxisValue(move) == doctest::Approx(0.0f));

  Frame(actions, {{Keys::D, false}}); /* only negative key left */
  CHECK(actions.AxisValue(move) == doctest::Approx(-1.0f));

  Frame(actions, {{Keys::A, false}});
  CHECK(actions.AxisValue(move) == doctest::Approx(0.0f));

  input::internal::ResetState();
  actions.UpdateActions();
}

TEST_CASE("InputActions: contexts gate which actions sample") {
  input::ActionMap actions;
  input::internal::ResetState();

  const u32 gameplay = actions.RegisterContext("test_gameplay");
  const u32 menu = actions.RegisterContext("test_menu");
  CHECK(gameplay != input::kInvalidId);
  CHECK(gameplay != menu);
  CHECK(actions.RegisterContext("test_gameplay") == gameplay); /* idempotent */

  const u32 shoot = actions.RegisterAction("ctx_shoot", gameplay);
  const u32 accept = actions.RegisterAction("ctx_accept", menu);
  actions.BindKey(shoot, Keys::G);
  actions.BindKey(accept, Keys::G);

  actions.SetActiveContext(gameplay);
  Frame(actions, {{Keys::G, true}});
  CHECK(actions.ActionDown(shoot));        /* active context fires */
  CHECK_FALSE(actions.ActionDown(accept)); /* inactive context suppressed */

  actions.SetActiveContext(menu);
  Frame(actions); /* G still held */
  CHECK_FALSE(actions.ActionDown(shoot));
  CHECK(actions.ActionDown(accept));
  CHECK_FALSE(actions.ActionPressed(accept));

  actions.SetActiveContext(input::kGlobalContext);
  input::internal::ResetState();
  actions.UpdateActions();
}

TEST_CASE("InputActions: bindings round-trip through .gbindings") {
  input::ActionMap actions;
  input::internal::ResetState();

  const u32 ctx = actions.RegisterContext("rt_ctx");
  const u32 act = actions.RegisterAction("rt_dash", ctx);
  const u32 axis = actions.RegisterAxis("rt_turn", ctx);
  actions.BindKey(act, Keys::Q);
  actions.BindAxisKeys(axis, Keys::E, Keys::Q);

  const std::filesystem::path path =
      std::filesystem::temp_directory_path() / "engine_test.gbindings";
  REQUIRE(actions.SaveBindings(path));

  /* Wipe live bindings, then restore from the file. */
  actions.ClearBindings();
  Frame(actions, {{Keys::Q, true}});
  CHECK_FALSE(actions.ActionDown(act)); /* binding gone after clear */

  REQUIRE(actions.LoadBindings(path));
  actions.SetActiveContext(actions.FindContext("rt_ctx"));
  Frame(actions);                                           /* Q held from previous frame */
  CHECK(actions.ActionDown(act));                           /* key binding restored */
  CHECK(actions.AxisValue(axis) == doctest::Approx(-1.0f)); /* Q = negative key */

  std::error_code ec;
  std::filesystem::remove(path, ec);
  actions.SetActiveContext(input::kGlobalContext);
  input::internal::ResetState();
  actions.UpdateActions();
}

TEST_CASE("InputActions: gamepad button rebind API - list/set/display, "
          "round-trips through .gbindings") {
  input::ActionMap actions;
  input::internal::ResetState();

  const u32 act = actions.RegisterAction("test_pad_action");
  CHECK(actions.ListActions().back().primary_pad_button == input::kNoGamepadButton);

  actions.BindGamepadButton(act, input::GamepadButton::A);
  {
    const auto info = actions.ListActions();
    const auto it = std::find_if(info.begin(), info.end(),
                                 [&](const input::ActionBindingInfo &a) { return a.id == act; });
    REQUIRE(it != info.end());
    CHECK(it->primary_pad_button == input::GamepadButton::A);
  }
  CHECK(input::GamepadButtonDisplayName(input::GamepadButton::A) == "A");
  CHECK(input::GamepadButtonDisplayName(input::GamepadButton::LeftShoulder) == "LB");
  CHECK(input::GamepadButtonDisplayName(input::kNoGamepadButton) == "-");

  actions.SetPrimaryGamepadButtonBinding(act, input::GamepadButton::B);
  {
    const auto info = actions.ListActions();
    const auto it = std::find_if(info.begin(), info.end(),
                                 [&](const input::ActionBindingInfo &a) { return a.id == act; });
    REQUIRE(it != info.end());
    CHECK(it->primary_pad_button == input::GamepadButton::B); /* replaced, not accumulated */
  }

  /* No physical gamepad is connected in the GPU-free test binary - the poll
     must fail safely rather than crash or read garbage XInput state. */
  input::GamepadButton picked;
  CHECK_FALSE(input::PollAnyPressedGamepadButton(picked));

  const std::filesystem::path path =
      std::filesystem::temp_directory_path() / "engine_test_pad.gbindings";
  REQUIRE(actions.SaveBindings(path));
  actions.ClearBindings();
  REQUIRE(actions.LoadBindings(path));
  {
    const auto info = actions.ListActions();
    const auto it = std::find_if(info.begin(), info.end(),
                                 [&](const input::ActionBindingInfo &a) { return a.id == act; });
    REQUIRE(it != info.end());
    CHECK(it->primary_pad_button == input::GamepadButton::B); /* survived save/load */
  }
  std::error_code ec;
  std::filesystem::remove(path, ec);
  input::internal::ResetState();
  actions.UpdateActions();
}

TEST_CASE("InputActions: an action added after the file was saved keeps its default binding") {
  const std::filesystem::path path =
      std::filesystem::temp_directory_path() / "engine_test_older.gbindings";
  {
    input::ActionMap older;
    older.BindKey(older.RegisterAction("Jump"), input::Keys::J);
    older.BindAxisKeys(older.RegisterAxis("MoveX"), input::Keys::L, input::Keys::K);
    REQUIRE(older.SaveBindings(path));
  }
  input::ActionMap actions;
  actions.BindKey(actions.RegisterAction("Jump"), input::Keys::Space);
  actions.BindKey(actions.RegisterAction("Dash"), input::Keys::Q);
  actions.BindAxisKeys(actions.RegisterAxis("MoveX"), input::Keys::D, input::Keys::A);
  actions.BindAxisKeys(actions.RegisterAxis("MoveZ"), input::Keys::S, input::Keys::W);
  REQUIRE(actions.LoadBindings(path));
  std::error_code ec;
  std::filesystem::remove(path, ec);

  CHECK(actions.ListActions()[0].primary_key == input::Keys::J);
  CHECK(actions.ListActions()[1].primary_key == input::Keys::Q);
  CHECK(actions.ListAxes()[0].positive_key == input::Keys::L);
  CHECK(actions.ListAxes()[1].positive_key == input::Keys::S);
  Frame(actions, {{input::Keys::Space, true}});
  CHECK_FALSE(actions.ActionDown(actions.FindAction("Jump")));
  Frame(actions, {{input::Keys::Space, false}, {input::Keys::J, true}});
  CHECK(actions.ActionDown(actions.FindAction("Jump")));
  input::internal::ResetState();
}

TEST_CASE("InputActions: an axis takes new keys and keeps its gamepad binding") {
  input::ActionMap actions;
  const u32 axis = actions.RegisterAxis("MoveX");
  CHECK(actions.ListAxes().front().positive_key == input::kNoKey);
  actions.BindAxisKeys(axis, input::Keys::D, input::Keys::A);
  actions.BindAxisKeys(axis, input::Keys::Right, input::Keys::Left);
  actions.BindGamepadAxis(axis, input::GamepadAxis::LeftX);

  actions.SetPrimaryAxisKeyBinding(axis, input::Keys::L, input::Keys::J);
  actions.SetPrimaryAxisKeyBinding(input::kInvalidId, input::Keys::K, input::Keys::K);
  const auto info = actions.ListAxes();
  REQUIRE(info.size() == 1u);
  CHECK(info.front().id == axis);
  CHECK(info.front().name == "MoveX");
  CHECK(info.front().positive_key == input::Keys::L);
  CHECK(info.front().negative_key == input::Keys::J);

  input::internal::ResetState();
  input::internal::ProcessKey(input::Keys::D, true);
  actions.UpdateActions();
  CHECK(actions.AxisValue(axis) == 0.0f);
  input::internal::ProcessKey(input::Keys::L, true);
  actions.UpdateActions();
  CHECK(actions.AxisValue(axis) == 1.0f);
  input::internal::ResetState();
  actions.InjectSyntheticGamepadAxisForTest(input::GamepadAxis::LeftX, -1.0f);
  actions.UpdateActions();
  CHECK(actions.AxisValue(axis) == -1.0f);
  actions.ClearSyntheticGamepadsForTest();
}

TEST_CASE("InputActions: rebinding the same key twice does not accumulate (A7)") {
  input::ActionMap actions;
  /* A hot-reloaded project DLL re-runs its binding setup; RegisterAction
     returns the same id, so Bind* must be idempotent or bindings grow once per
     reload. */
  const u32 act = actions.RegisterAction("test_a7_action");
  actions.BindKey(act, Keys::K);
  actions.BindKey(act, Keys::K);
  actions.BindKey(act, Keys::K);

  const std::filesystem::path path = std::filesystem::temp_directory_path() / "a7.gbindings";
  REQUIRE(actions.SaveBindings(path));
  std::ifstream in(path);
  const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  in.close();
  std::filesystem::remove(path);

  /* Exactly one serialized key entry for this action. */
  const mosaic::Result<mosaic::JsonValue> j = mosaic::JsonValue::Parse(text);
  REQUIRE(j.has_value());
  const std::optional<mosaic::JsonView> actions_json = j->Find("actions");
  REQUIRE(actions_json.has_value());
  bool found = false;
  for (u64 i = 0; i < actions_json->Size(); ++i) {
    const mosaic::JsonView ja = actions_json->At(i);
    const std::optional<mosaic::JsonView> name = ja.Find("name");
    if (!name || name->AsString().value_or(std::string_view{}) != "test_a7_action")
      continue;
    found = true;
    const std::optional<mosaic::JsonView> keys = ja.Find("keys");
    REQUIRE(keys.has_value());
    CHECK(keys->Size() == 1);
  }
  CHECK(found);
}

TEST_CASE("InputActions: context stack push/pop/depth/reset and gating") {
  input::ActionMap actions;
  input::internal::ResetState();
  actions.ResetContextStack();

  CHECK(actions.ContextStackDepth() == 1u);
  CHECK(actions.ActiveContext() == input::kGlobalContext);
  CHECK_FALSE(actions.PopContext());

  const u32 gameplay = actions.RegisterContext("stack_gameplay");
  const u32 pause = actions.RegisterContext("stack_pause");
  const u32 global_act = actions.RegisterAction("stack_global_act", input::kGlobalContext);
  const u32 jump_act = actions.RegisterAction("stack_jump_act", gameplay);
  const u32 resume_act = actions.RegisterAction("stack_resume_act", pause);

  actions.InjectSyntheticActionPressForTest(global_act, true);
  actions.InjectSyntheticActionPressForTest(jump_act, true);
  actions.InjectSyntheticActionPressForTest(resume_act, true);

  /* Push gameplay onto base global context. */
  actions.PushContext(gameplay);
  CHECK(actions.ContextStackDepth() == 2u);
  CHECK(actions.ActiveContext() == gameplay);
  actions.UpdateActions(0.016f);
  CHECK(actions.ActionDown(global_act));
  CHECK(actions.ActionDown(jump_act));
  CHECK_FALSE(actions.ActionDown(resume_act));

  /* Push pause on top of gameplay: gameplay disabled, global stays active. */
  actions.PushContext(pause);
  CHECK(actions.ContextStackDepth() == 3u);
  CHECK(actions.ActiveContext() == pause);
  actions.UpdateActions(0.016f);
  CHECK(actions.ActionDown(global_act));
  CHECK_FALSE(actions.ActionDown(jump_act));
  CHECK(actions.ActionDown(resume_act));

  /* Pop pause: gameplay restored as active context. */
  CHECK(actions.PopContext());
  CHECK(actions.ContextStackDepth() == 2u);
  CHECK(actions.ActiveContext() == gameplay);
  actions.UpdateActions(0.016f);
  CHECK(actions.ActionDown(global_act));
  CHECK(actions.ActionDown(jump_act));
  CHECK_FALSE(actions.ActionDown(resume_act));

  /* SetActiveContext replaces only the top of stack without changing depth. */
  actions.SetActiveContext(pause);
  CHECK(actions.ContextStackDepth() == 2u);
  CHECK(actions.ActiveContext() == pause);

  /* Pop back to base global context, then PopContext returns false. */
  CHECK(actions.PopContext());
  CHECK(actions.ContextStackDepth() == 1u);
  CHECK(actions.ActiveContext() == input::kGlobalContext);
  CHECK_FALSE(actions.PopContext());

  /* ResetContextStack clears arbitrary nesting back to [kGlobalContext]. */
  actions.PushContext(gameplay);
  actions.PushContext(pause);
  CHECK(actions.ContextStackDepth() == 3u);
  actions.ResetContextStack();
  CHECK(actions.ContextStackDepth() == 1u);
  CHECK(actions.ActiveContext() == input::kGlobalContext);

  actions.InjectSyntheticActionPressForTest(global_act, false);
  actions.InjectSyntheticActionPressForTest(jump_act, false);
  actions.InjectSyntheticActionPressForTest(resume_act, false);
  actions.UpdateActions(0.016f);
}

TEST_CASE("InputActions: ActionHeldDuration accumulates and resets on release") {
  input::ActionMap actions;
  input::internal::ResetState();
  actions.ResetContextStack();

  const u32 charge = actions.RegisterAction("test_charge_hold");
  input::ActionRef charge_ref(actions, "test_charge_hold");

  actions.InjectSyntheticActionPressForTest(charge, false);
  actions.UpdateActions(0.05f);
  CHECK(actions.ActionHeldDuration(charge) == doctest::Approx(0.0f));
  CHECK(charge_ref.HeldDuration() == doctest::Approx(0.0f));

  actions.InjectSyntheticActionPressForTest(charge, true);
  actions.UpdateActions(0.10f);
  CHECK(actions.ActionDown(charge));
  CHECK(actions.ActionHeldDuration(charge) == doctest::Approx(0.10f));
  CHECK(charge_ref.HeldDuration() == doctest::Approx(0.10f));

  actions.UpdateActions(0.25f);
  CHECK(actions.ActionHeldDuration(charge) == doctest::Approx(0.35f));

  actions.UpdateActions(0.15f);
  CHECK(actions.ActionHeldDuration(charge) == doctest::Approx(0.50f));

  /* Releasing resets held duration back to zero. */
  actions.InjectSyntheticActionPressForTest(charge, false);
  actions.UpdateActions(0.05f);
  CHECK_FALSE(actions.ActionDown(charge));
  CHECK(actions.ActionHeldDuration(charge) == doctest::Approx(0.0f));
  CHECK(charge_ref.HeldDuration() == doctest::Approx(0.0f));
}

TEST_CASE("InputActions: ConsumeBufferedAction window, single-use, and expiry") {
  input::ActionMap actions;
  input::internal::ResetState();
  actions.ResetContextStack();

  const u32 dodge = actions.RegisterAction("test_dodge_buffer");
  input::ActionRef dodge_ref(actions, "test_dodge_buffer");

  actions.InjectSyntheticActionPressForTest(dodge, false);
  actions.UpdateActions(0.05f);
  CHECK_FALSE(actions.ConsumeBufferedAction(dodge, 0.20f));

  /* Press on frame 1, release on frame 2, consume within window on frame 3. */
  actions.InjectSyntheticActionPressForTest(dodge, true);
  actions.UpdateActions(0.05f);
  CHECK(actions.ActionPressed(dodge));

  actions.InjectSyntheticActionPressForTest(dodge, false);
  actions.UpdateActions(0.05f); /* age = 0.05s */
  actions.UpdateActions(0.05f); /* age = 0.10s */

  CHECK(dodge_ref.ConsumeBuffered(0.15f));
  /* Second consumption must fail because the buffer is single-use. */
  CHECK_FALSE(actions.ConsumeBufferedAction(dodge, 0.15f));

  /* Press again and let the buffer window expire. */
  actions.InjectSyntheticActionPressForTest(dodge, true);
  actions.UpdateActions(0.05f); /* age = 0.0s */
  actions.InjectSyntheticActionPressForTest(dodge, false);
  actions.UpdateActions(0.10f); /* age = 0.10s */
  actions.UpdateActions(0.10f); /* age = 0.20s > 0.15s */

  CHECK_FALSE(actions.ConsumeBufferedAction(dodge, 0.15f));
}

TEST_CASE("InputActions: ApplyAxisDeadzone and ApplyRadialDeadzone curves") {
  input::ActionMap actions;
  const input::GamepadDeadzoneConfig cfg{0.15f, 0.95f, 1.5f};

  /* Config getter/setter round-trip. */
  const input::GamepadDeadzoneConfig saved = actions.GamepadDeadzone();
  actions.SetGamepadDeadzone(cfg);
  const input::GamepadDeadzoneConfig got = actions.GamepadDeadzone();
  CHECK(got.inner_deadzone == doctest::Approx(0.15f));
  CHECK(got.outer_deadzone == doctest::Approx(0.95f));
  CHECK(got.response_exponent == doctest::Approx(1.5f));
  actions.SetGamepadDeadzone(saved);

  /* Below inner deadzone maps to 0. */
  CHECK(input::ApplyAxisDeadzone(0.0f, cfg) == doctest::Approx(0.0f));
  CHECK(input::ApplyAxisDeadzone(0.10f, cfg) == doctest::Approx(0.0f));
  CHECK(input::ApplyAxisDeadzone(-0.15f, cfg) == doctest::Approx(0.0f));

  /* At or above outer deadzone saturates to +/-1. */
  CHECK(input::ApplyAxisDeadzone(0.95f, cfg) == doctest::Approx(1.0f));
  CHECK(input::ApplyAxisDeadzone(1.0f, cfg) == doctest::Approx(1.0f));
  CHECK(input::ApplyAxisDeadzone(-0.95f, cfg) == doctest::Approx(-1.0f));
  CHECK(input::ApplyAxisDeadzone(-1.0f, cfg) == doctest::Approx(-1.0f));

  /* Monotonic nonlinear curve and odd symmetry. */
  const f32 v1 = input::ApplyAxisDeadzone(0.35f, cfg);
  const f32 v2 = input::ApplyAxisDeadzone(0.55f, cfg);
  const f32 v3 = input::ApplyAxisDeadzone(0.75f, cfg);
  CHECK(v1 > 0.0f);
  CHECK(v1 < v2);
  CHECK(v2 < v3);
  CHECK(v3 < 1.0f);
  /* Midpoint t = (0.55 - 0.15) / (0.95 - 0.15) = 0.5; 0.5^1.5 < 0.5. */
  CHECK(v2 < 0.5f);
  CHECK(input::ApplyAxisDeadzone(-0.55f, cfg) == doctest::Approx(-v2));

  /* Radial deadzone: inside inner -> (0, 0). */
  const glm::vec2 r_zero = input::ApplyRadialDeadzone(glm::vec2{0.08f, -0.08f}, cfg);
  CHECK(r_zero.x == doctest::Approx(0.0f));
  CHECK(r_zero.y == doctest::Approx(0.0f));

  /* Radial deadzone: outside outer -> unit vector preserving direction. */
  const glm::vec2 r_sat = input::ApplyRadialDeadzone(glm::vec2{0.8f, 0.8f}, cfg);
  CHECK(glm::length(r_sat) == doctest::Approx(1.0f));
  CHECK(r_sat.x == doctest::Approx(r_sat.y));

  /* Radial deadzone: intermediate point preserves direction and symmetry. */
  const glm::vec2 dir{0.6f, 0.8f}; /* unit length */
  const glm::vec2 r_mid = input::ApplyRadialDeadzone(dir * 0.55f, cfg);
  CHECK(glm::length(r_mid) == doctest::Approx(v2));
  CHECK(r_mid.x == doctest::Approx(dir.x * v2));
  CHECK(r_mid.y == doctest::Approx(dir.y * v2));

  const glm::vec2 r_neg = input::ApplyRadialDeadzone(-dir * 0.55f, cfg);
  CHECK(r_neg.x == doctest::Approx(-r_mid.x));
  CHECK(r_neg.y == doctest::Approx(-r_mid.y));
}

TEST_CASE("Input actions and context stacks are independent") {
  input::ActionMap a, b;
  a.RegisterAction("only_a");
  a.PushContext(a.RegisterContext("menu"));
  CHECK(b.FindAction("only_a") == input::kInvalidId);
  CHECK(b.ContextStackDepth() == 1u);
  CHECK(a.ContextStackDepth() == 2u);
}

TEST_CASE("InputActions: scaled radial deadzone through ActionMap stick bindings") {
  input::ActionMap actions;
  input::internal::ResetState();
  actions.SetGamepadDeadzone(input::GamepadDeadzoneConfig{0.20f, 0.90f, 1.0f});

  const u32 move_x = actions.RegisterAxis("radial_move_x");
  const u32 move_y = actions.RegisterAxis("radial_move_y");
  actions.BindGamepadAxis(move_x, input::GamepadAxis::LeftX);
  actions.BindGamepadAxis(move_y, input::GamepadAxis::LeftY);

  /* Inside inner deadzone -> (0, 0). */
  actions.InjectSyntheticGamepadAxisForTest(input::GamepadAxis::LeftX, 0.10f);
  actions.InjectSyntheticGamepadAxisForTest(input::GamepadAxis::LeftY, -0.10f);
  actions.UpdateActions();
  CHECK(actions.ReadStick(input::GamepadStick::Left).x == doctest::Approx(0.0f));
  CHECK(actions.ReadStick(input::GamepadStick::Left).y == doctest::Approx(0.0f));
  CHECK(actions.AxisValue(move_x) == doctest::Approx(0.0f));
  CHECK(actions.AxisValue(move_y) == doctest::Approx(0.0f));

  /* Pure diagonal just outside radial deadzone (each component < 0.20 so an
     axial deadzone would zero both, while radial produces a smooth diagonal). */
  actions.InjectSyntheticGamepadAxisForTest(input::GamepadAxis::LeftX, 0.18f);
  actions.InjectSyntheticGamepadAxisForTest(input::GamepadAxis::LeftY, 0.18f);
  actions.UpdateActions();
  const f32 diag_mag = std::sqrt(0.18f * 0.18f + 0.18f * 0.18f);
  const f32 expected_scaled = (diag_mag - 0.20f) / (0.90f - 0.20f);
  const f32 expected_comp = (0.18f / diag_mag) * expected_scaled;
  const glm::vec2 diag_stick = actions.ReadStick(input::GamepadStick::Left);
  CHECK(diag_stick.x == doctest::Approx(expected_comp));
  CHECK(diag_stick.y == doctest::Approx(expected_comp));
  CHECK(actions.AxisValue(move_x) == doctest::Approx(expected_comp));
  CHECK(actions.AxisValue(move_y) == doctest::Approx(expected_comp));
  CHECK(actions.MoveAxis2(move_x, move_y).x == doctest::Approx(expected_comp));
  CHECK(actions.MoveAxis2(move_x, move_y).y == doctest::Approx(expected_comp));

  /* Off-cardinal diagonal with small Y (< inner_deadzone) must NOT snap Y to 0. */
  actions.InjectSyntheticGamepadAxisForTest(input::GamepadAxis::LeftX, 0.55f);
  actions.InjectSyntheticGamepadAxisForTest(input::GamepadAxis::LeftY, 0.12f);
  actions.UpdateActions();
  CHECK(actions.AxisValue(move_y) > 0.0f);
  CHECK(actions.AxisValue(move_x) > actions.AxisValue(move_y));

  /* Full deflection saturates cleanly to unit magnitude 1.0. */
  actions.InjectSyntheticGamepadAxisForTest(input::GamepadAxis::LeftX, 0.90f);
  actions.InjectSyntheticGamepadAxisForTest(input::GamepadAxis::LeftY, 0.90f);
  actions.UpdateActions();
  const glm::vec2 full_stick = actions.ReadStick(input::GamepadStick::Left);
  CHECK(glm::length(full_stick) == doctest::Approx(1.0f));
  CHECK(full_stick.x == doctest::Approx(full_stick.y));

  /* Degenerate inner_deadzone >= outer_deadzone clamps cleanly without NaN. */
  const input::GamepadDeadzoneConfig degenerate{0.60f, 0.40f, 1.0f};
  const glm::vec2 d_in = input::ApplyRadialDeadzone(glm::vec2{0.30f, 0.30f}, degenerate);
  CHECK(d_in.x == doctest::Approx(0.0f));
  CHECK(d_in.y == doctest::Approx(0.0f));
  const glm::vec2 d_out = input::ApplyRadialDeadzone(glm::vec2{0.60f, 0.80f}, degenerate);
  CHECK(glm::length(d_out) == doctest::Approx(1.0f));
  CHECK(d_out.x == doctest::Approx(0.60f));
  CHECK(d_out.y == doctest::Approx(0.80f));

  actions.ClearSyntheticGamepadsForTest();
  actions.UpdateActions();
}

TEST_CASE("InputActions: MouseDeltaX/MouseDeltaY/MouseWheelY axis bindings with scale and invert") {
  input::ActionMap actions;
  input::internal::ResetState();

  const u32 look_x = actions.RegisterAxis("mouse_look_x");
  const u32 look_y = actions.RegisterAxis("mouse_look_y");
  const u32 zoom = actions.RegisterAxis("mouse_zoom");
  const u32 hscroll = actions.RegisterAxis("mouse_hscroll");

  actions.BindMouseAxis(look_x, input::MouseAxis::MouseDeltaX, 0.25f, false);
  actions.BindMouseAxis(look_y, input::MouseAxis::MouseDeltaY, 0.50f, true);
  actions.BindMouseAxis(zoom, input::MouseAxis::MouseWheelY, 2.0f, false);
  actions.BindMouseAxis(hscroll, input::MouseAxis::MouseWheelX, 1.5f, true);

  input::Update();
  input::internal::ProcessMouseDeltaF(12.0f, -8.0f);
  input::internal::ProcessMouseWheel(3);
  input::internal::ProcessMouseHWheel(-2);
  actions.UpdateActions();

  /* Unbounded scaled mouse delta: 12 * 0.25 = 3.0; inverted Y: -8 * 0.50 * -1 = +4.0. */
  CHECK(actions.AxisValue(look_x) == doctest::Approx(3.0f));
  CHECK(actions.AxisValue(look_y) == doctest::Approx(4.0f));
  CHECK(actions.AxisValue(zoom) == doctest::Approx(6.0f));
  CHECK(actions.AxisValue(hscroll) == doctest::Approx(3.0f));

  /* Subsequent frame with zero deltas clears back to 0. */
  input::Update();
  actions.UpdateActions();
  CHECK(actions.AxisValue(look_x) == doctest::Approx(0.0f));
  CHECK(actions.AxisValue(look_y) == doctest::Approx(0.0f));
  CHECK(actions.AxisValue(zoom) == doctest::Approx(0.0f));
  CHECK(actions.AxisValue(hscroll) == doctest::Approx(0.0f));

  /* Round-trip mouse axis bindings (scale + invert) through .gbindings. */
  const std::filesystem::path path =
      std::filesystem::temp_directory_path() / "engine_test_mouse_axes.gbindings";
  REQUIRE(actions.SaveBindings(path));
  actions.ClearBindings();
  REQUIRE(actions.LoadBindings(path));

  input::Update();
  input::internal::ProcessMouseDeltaF(10.0f, 4.0f);
  input::internal::ProcessMouseWheel(-1);
  actions.UpdateActions();
  CHECK(actions.AxisValue(look_x) == doctest::Approx(2.5f));
  CHECK(actions.AxisValue(look_y) == doctest::Approx(-2.0f));
  CHECK(actions.AxisValue(zoom) == doctest::Approx(-2.0f));

  std::error_code ec;
  std::filesystem::remove(path, ec);
  input::internal::ResetState();
  actions.UpdateActions();
}

TEST_CASE(
    "InputActions: chorded Ctrl+S suppresses bare S while unbound Shift+W still triggers bare W") {
  input::ActionMap actions;
  input::internal::ResetState();

  const u32 save = actions.RegisterAction("Save");
  const u32 move_back = actions.RegisterAction("MoveBack");
  const u32 move_forward = actions.RegisterAction("MoveForward");

  actions.BindKey(save, Keys::S, input::KeyModifiers::Control);
  actions.BindKey(move_back, Keys::S);
  actions.BindKey(move_forward, Keys::W);

  /* Frame 1: press Ctrl+S -> Save triggers, bare MoveBack does NOT leak. */
  input::Update();
  input::internal::ProcessKey(Keys::LControl, true);
  input::internal::ProcessKey(Keys::S, true);
  actions.UpdateActions();
  CHECK(actions.ActionDown(save));
  CHECK(actions.ActionPressed(save));
  CHECK_FALSE(actions.ActionDown(move_back));
  CHECK_FALSE(actions.ActionPressed(move_back));

  /* Release Ctrl+S. */
  input::Update();
  input::internal::ProcessKey(Keys::S, false);
  input::internal::ProcessKey(Keys::LControl, false);
  actions.UpdateActions();
  CHECK_FALSE(actions.ActionDown(save));
  CHECK_FALSE(actions.ActionDown(move_back));

  /* Frame 3: press Shift+W with no Shift+W chord bound -> bare MoveForward fires. */
  input::Update();
  input::internal::ProcessKey(Keys::LShift, true);
  input::internal::ProcessKey(Keys::W, true);
  actions.UpdateActions();
  CHECK(actions.ActionDown(move_forward));
  CHECK(actions.ActionPressed(move_forward));

  input::internal::ResetState();
  actions.UpdateActions();
}

TEST_CASE("InputActions: binding file failures are reported and keep current bindings") {
  input::ActionMap actions;
  const u32 act = actions.RegisterAction("test_errors_action");
  actions.BindKey(act, Keys::K);
  const std::filesystem::path dir = std::filesystem::temp_directory_path();

  const VoidResult missing = actions.LoadBindings(dir / "no_such_file.gbindings");
  REQUIRE_FALSE(missing.has_value());
  CHECK(missing.error().category == ErrorCategory::FileNotFound);

  const std::filesystem::path broken = dir / "broken.gbindings";
  {
    std::ofstream out(broken);
    out << "{ not json";
  }
  const VoidResult parsed = actions.LoadBindings(broken);
  REQUIRE_FALSE(parsed.has_value());
  CHECK(parsed.error().message.find("broken.gbindings") != std::string::npos);
  CHECK(actions.ListActions().back().primary_key == Keys::K);

  /* The parent is a regular file, so nothing can be written below it. */
  const VoidResult saved = actions.SaveBindings(broken / "child.gbindings");
  CHECK_FALSE(saved.has_value());
  std::filesystem::remove(broken);
}

TEST_CASE("InputActions: binding files name keys and buttons and keep modifiers") {
  input::ActionMap actions;
  const u32 save = actions.RegisterAction("save");
  const u32 turn = actions.RegisterAxis("turn");
  actions.BindKey(save, Keys::S, input::KeyModifiers::Control | input::KeyModifiers::Shift);
  actions.BindButton(save, input::Buttons::X1);
  actions.BindGamepadButton(save, input::GamepadButton::Start);
  actions.BindAxisKeys(turn, Keys::Right, input::kNoKey);
  actions.BindGamepadAxis(turn, input::GamepadAxis::RightX, -2.0f);

  const std::filesystem::path path = std::filesystem::temp_directory_path() / "named.gbindings";
  REQUIRE(actions.SaveBindings(path));
  std::ifstream in(path);
  const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  in.close();
  for (const char *name :
       {"\"S\"", "\"Control\"", "\"Shift\"", "\"X1\"", "\"Start\"", "\"Right\"", "\"RightX\""})
    CHECK_MESSAGE(text.find(name) != std::string::npos, name);

  input::ActionMap loaded;
  REQUIRE(loaded.LoadBindings(path));
  REQUIRE(loaded.SaveBindings(path));
  std::ifstream again(path);
  const std::string round_trip((std::istreambuf_iterator<char>(again)),
                               std::istreambuf_iterator<char>());
  again.close();
  CHECK(round_trip == text);
  std::filesystem::remove(path);
}

TEST_CASE("InputActions: unknown and out-of-range binding values are rejected with their place") {
  input::ActionMap actions;
  const u32 act = actions.RegisterAction("kept");
  actions.BindKey(act, Keys::K);
  const std::filesystem::path path = std::filesystem::temp_directory_path() / "bad.gbindings";

  const auto rejected = [&](const std::string &body, const char *expected) {
    {
      std::ofstream out(path);
      out << body;
    }
    const VoidResult loaded = actions.LoadBindings(path);
    REQUIRE_FALSE_MESSAGE(loaded.has_value(), body);
    CHECK_MESSAGE(loaded.error().message.find(expected) != std::string::npos,
                  loaded.error().message);
    CHECK(actions.ListActions().front().primary_key == Keys::K);
  };
  const auto action = [](const std::string &members) {
    return R"({"version":1,"actions":[{"name":"a",)" + members + "}]}";
  };
  const auto axis = [](const std::string &members) {
    return R"({"version":1,"axes":[{"name":"x",)" + members + "}]}";
  };

  rejected(R"({"actions":[]})", "'version' must be 1");
  rejected(R"({"version":2})", "'version' must be 1");
  rejected(R"({"version":1,"extra":0})", "unknown member 'extra'");
  rejected(R"({"version":1,"actions":[{"name":""}]})", "actions[0]");
  rejected(action(R"("keys":[{"key":"Spce"}])"), "actions[0].keys[0].key: unknown key 'Spce'");
  rejected(action(R"("keys":[{"key":32}])"), "expected a key name");
  rejected(action(R"("keys":[{"key":"A","modifiers":["Hyper"]}])"), "unknown modifier 'Hyper'");
  rejected(action(R"("mouse_buttons":["X9"])"), "unknown mouse button");
  rejected(action(R"("gamepad_buttons":[0])"), "expected a gamepad button name");
  rejected(action(R"("pad_buttons":[])"), "unknown member 'pad_buttons'");
  rejected(axis(R"("gamepad_axes":[{"axis":"LeftZ"}])"), "unknown gamepad axis");
  rejected(axis(R"("gamepad_axes":[{"axis":"LeftX","scale":1e9}])"), "'scale' must be a number");
  rejected(axis(R"("mouse_axes":[{"axis":"MouseDeltaX","invert":1}])"), "'invert'");
  rejected(axis(R"("keys":[{}])"), "needs 'positive' or 'negative'");

  std::string many = R"("gamepad_buttons":["A")";
  for (int i = 0; i < 32; ++i)
    many += R"(,"A")";
  rejected(action(many + "]"), "more than 32 elements");
  std::filesystem::remove(path);

  actions.BindKey(act, static_cast<Keys>(0x07));
  const VoidResult unnamed = actions.SaveBindings(path);
  REQUIRE_FALSE(unnamed.has_value());
  CHECK(unnamed.error().message.find("no name") != std::string::npos);
  CHECK_FALSE(std::filesystem::exists(path));
}

TEST_CASE("InputActions: every connected gamepad is read unless one is selected") {
  input::ActionMap actions;
  input::internal::ResetState();
  const u32 jump = actions.RegisterAction("pad_jump");
  const u32 move = actions.RegisterAxis("pad_move");
  const u32 aim = actions.RegisterAxis("pad_aim");
  actions.BindGamepadButton(jump, input::GamepadButton::A);
  actions.BindGamepadAxis(move, input::GamepadAxis::LeftX);
  actions.BindGamepadAxis(aim, input::GamepadAxis::RightTrigger);
  actions.SetGamepadDeadzone(input::GamepadDeadzoneConfig{0.0f, 1.0f, 1.0f});

  actions.InjectSyntheticGamepadAxisForTest(input::GamepadAxis::LeftX, 0.25f, 0u);
  actions.InjectSyntheticGamepadAxisForTest(input::GamepadAxis::LeftX, -0.75f, 2u);
  actions.InjectSyntheticGamepadAxisForTest(input::GamepadAxis::RightTrigger, 0.5f, 0u);
  actions.InjectSyntheticGamepadButtonForTest(input::GamepadButton::A, true, 2u);
  actions.UpdateActions();
  CHECK(actions.ActionDown(jump));
  CHECK(actions.AxisValue(move) == doctest::Approx(-0.75f));
  CHECK(actions.AxisValue(aim) == doctest::Approx(0.5f));

  REQUIRE(actions.SetGamepad(0u));
  actions.UpdateActions();
  CHECK_FALSE(actions.ActionDown(jump));
  CHECK(actions.AxisValue(move) == doctest::Approx(0.25f));

  REQUIRE(actions.SetGamepad(2u));
  actions.UpdateActions();
  CHECK(actions.ActionDown(jump));
  CHECK(actions.AxisValue(aim) == doctest::Approx(0.0f));

  CHECK_FALSE(actions.SetGamepad(input::MAX_GAMEPADS));
  CHECK(actions.Gamepad() == 2u);
}

TEST_CASE("InputActions: UI gamepad capture silences pad buttons, sticks and triggers") {
  input::ActionMap actions;
  input::internal::ResetState();
  const u32 jump = actions.RegisterAction("capture_jump");
  const u32 move = actions.RegisterAxis("capture_move");
  actions.BindGamepadButton(jump, input::GamepadButton::A);
  actions.BindGamepadAxis(move, input::GamepadAxis::LeftX);
  actions.InjectSyntheticGamepadButtonForTest(input::GamepadButton::A, true);
  actions.InjectSyntheticGamepadAxisForTest(input::GamepadAxis::LeftX, 1.0f);
  actions.InjectSyntheticGamepadAxisForTest(input::GamepadAxis::LeftTrigger, 1.0f);
  actions.UpdateActions();
  CHECK(actions.ActionDown(jump));
  CHECK(actions.AxisValue(move) == doctest::Approx(1.0f));

  input::SetCaptureGamepad(true);
  actions.UpdateActions();
  CHECK(input::IsGamepadCaptured());
  CHECK_FALSE(actions.ActionDown(jump));
  CHECK(actions.AxisValue(move) == doctest::Approx(0.0f));
  CHECK(actions.ReadAxis(input::GamepadAxis::LeftTrigger) == doctest::Approx(0.0f));

  input::SetCaptureGamepad(false);
  actions.UpdateActions();
  CHECK(actions.ActionDown(jump));
}

TEST_CASE("SaveBindings refuses what LoadBindings would reject") {
  mosaic::input::ActionMap map;
  map.RegisterAction(std::string(129, 'a'));
  const std::filesystem::path file =
      std::filesystem::temp_directory_path() / "mosaic_bindings_limits.json";
  std::filesystem::remove(file);
  CHECK_FALSE(map.SaveBindings(file).has_value());
  CHECK_FALSE(std::filesystem::exists(file));
}

TEST_CASE("InputActions: higher-specificity chord suppresses shorter chord and key axes") {
  input::ActionMap actions;
  const u32 save = actions.RegisterAction("save");
  const u32 save_as = actions.RegisterAction("save_as");
  const u32 move = actions.RegisterAxis("move");
  actions.BindKey(save, Keys::S, input::KeyModifiers::Control);
  actions.BindKey(save_as, Keys::S, input::KeyModifiers::Control | input::KeyModifiers::Shift);
  actions.BindAxisKeys(move, Keys::W, Keys::S);

  input::internal::ProcessKey(Keys::LControl, true);
  input::internal::ProcessKey(Keys::LShift, true);
  input::internal::ProcessKey(Keys::S, true);
  actions.UpdateActions();
  CHECK(actions.ActionDown(save_as));
  CHECK_FALSE(actions.ActionDown(save));
  CHECK(actions.AxisValue(move) == doctest::Approx(0.0f));
  input::internal::ProcessKey(Keys::S, false);
  input::internal::ProcessKey(Keys::LShift, false);
  input::internal::ProcessKey(Keys::LControl, false);
}
