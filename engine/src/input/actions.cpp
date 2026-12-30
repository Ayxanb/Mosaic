#include <mosaic/input/actions.hpp>
#include <mosaic/input/detail/synthetic_input.hpp>

#include <mosaic/base/reflect.hpp>

#include <mosaic/platform/filesystem.hpp>
#include <mosaic/platform/gamepad.hpp>
#include <mosaic/platform/input.hpp>

#include <mosaic_internal/bounded_json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

/* The names used in binding files. */
MOSAIC_REFLECT_ENUM(::mosaic::input::Keys, A, B, C, D, E, F, G, H, I, J, K, L, M, N, O, P, Q, R, S,
                    T, U, V, W, X, Y, Z, Num0, Num1, Num2, Num3, Num4, Num5, Num6, Num7, Num8, Num9,
                    F1, F2, F3, F4, F5, F6, F7, F8, F9, F10, F11, F12, F13, F14, F15, F16, F17, F18,
                    F19, F20, F21, F22, F23, F24, Escape, Tab, CapsLock, Shift, Control, Alt, Enter,
                    Space, Backspace, LShift, RShift, LControl, RControl, LAlt, RAlt, LWin, RWin,
                    Insert, Delete, Home, End, PageUp, PageDown, Left, Up, Right, Down, NumLock,
                    ScrollLock, Numpad0, Numpad1, Numpad2, Numpad3, Numpad4, Numpad5, Numpad6,
                    Numpad7, Numpad8, Numpad9, NumpadMultiply, NumpadAdd, NumpadSeparator,
                    NumpadSubtract, NumpadDecimal, NumpadDivide, PrintScreen, Pause, Apps, Sleep,
                    Semicolon, Equals, Comma, Minus, Period, Slash, Grave, LBracket, Backslash,
                    RBracket, Apostrophe)
MOSAIC_REFLECT_ENUM(::mosaic::input::KeyModifiers, Shift, Control, Alt)
MOSAIC_REFLECT_ENUM(::mosaic::input::Buttons, Left, Right, Middle, X1, X2)
MOSAIC_REFLECT_ENUM(::mosaic::input::GamepadButton, A, B, X, Y, DpadUp, DpadDown, DpadLeft,
                    DpadRight, LeftShoulder, RightShoulder, LeftThumb, RightThumb, Start, Back)
MOSAIC_REFLECT_ENUM(::mosaic::input::GamepadAxis, LeftX, LeftY, RightX, RightY, LeftTrigger,
                    RightTrigger)
MOSAIC_REFLECT_ENUM(::mosaic::input::MouseAxis, MouseDeltaX, MouseDeltaY, MouseWheelX, MouseWheelY)

namespace mosaic::input {

struct KeyBinding {
  Keys key = kNoKey;
  KeyModifiers modifiers = KeyModifiers::None;
  bool operator==(const KeyBinding &) const noexcept = default;
};

static bool ModifiersSatisfied(KeyModifiers required) noexcept {
  if (required == KeyModifiers::None)
    return true;
  if (HasModifier(required, KeyModifiers::Shift)) {
    if (!IsKeyDown(Keys::Shift) && !IsKeyDown(Keys::LShift) && !IsKeyDown(Keys::RShift))
      return false;
  }
  if (HasModifier(required, KeyModifiers::Control)) {
    if (!IsKeyDown(Keys::Control) && !IsKeyDown(Keys::LControl) && !IsKeyDown(Keys::RControl))
      return false;
  }
  if (HasModifier(required, KeyModifiers::Alt)) {
    if (!IsKeyDown(Keys::Alt) && !IsKeyDown(Keys::LAlt) && !IsKeyDown(Keys::RAlt))
      return false;
  }
  return true;
}

static int ModifierBitCount(KeyModifiers mods) noexcept {
  int count = 0;
  if (HasModifier(mods, KeyModifiers::Shift))
    ++count;
  if (HasModifier(mods, KeyModifiers::Control))
    ++count;
  if (HasModifier(mods, KeyModifiers::Alt))
    ++count;
  return count;
}

struct ActionState {
  std::string name;
  u32 context = kGlobalContext;
  std::vector<KeyBinding> keys;
  std::vector<Buttons> buttons;
  std::vector<GamepadButton> pad_buttons;
  bool down = false;
  bool prev = false;
  bool synthetic_down = false;
  bool was_active = true;
  f32 held_duration = 0.0f;
  bool buffered = false;
  f32 buffer_age = 0.0f;
};

struct AxisState {
  std::string name;
  u32 context = kGlobalContext;
  struct KeyPair {
    Keys positive;
    Keys negative;
  };
  struct PadAxis {
    GamepadAxis axis;
    f32 scale;
  };
  struct MouseAxisBinding {
    MouseAxis axis;
    f32 scale;
    bool invert;
  };
  std::vector<KeyPair> key_pairs;
  std::vector<PadAxis> pad_axes;
  std::vector<MouseAxisBinding> mouse_axes;
  f32 value = 0.0f;
};

struct DragTrackEntry {
  bool pressed = false;
  MouseDragState state{};
};

struct ActionMap::State {
  std::vector<ActionState> actions;
  std::vector<AxisState> axes;
  std::vector<std::string> contexts{""};
  std::vector<u32> stack{kGlobalContext};
  GamepadDeadzoneConfig deadzone{};
  f32 drag_threshold_px = 4.0f;
  std::array<DragTrackEntry, static_cast<std::size_t>(Buttons::MAX_BUTTONS)> drags{};
  i32 wheel_delta = 0;
  i32 hwheel_delta = 0;
  glm::vec2 left_stick{0.0f, 0.0f};
  glm::vec2 right_stick{0.0f, 0.0f};
  f32 left_trigger = 0.0f;
  f32 right_trigger = 0.0f;
  struct SyntheticPad {
    bool active = false;
    std::array<f32, static_cast<std::size_t>(GamepadAxis::MAX_AXES)> axes{};
    std::array<bool, static_cast<std::size_t>(GamepadButton::MAX_BUTTONS)> buttons{};
  };
  std::array<SyntheticPad, MAX_GAMEPADS> synthetic_pads{};
  u32 gamepad = kAnyGamepad;

  [[nodiscard]] bool Reads(u32 pad) const {
    return (gamepad == kAnyGamepad || gamepad == pad) &&
           (synthetic_pads[pad].active || GamepadConnected(pad));
  }

  [[nodiscard]] bool PadButtonDown(GamepadButton button) const {
    const auto index = static_cast<std::size_t>(button);
    if (IsGamepadCaptured() || button >= GamepadButton::MAX_BUTTONS)
      return false;
    for (u32 pad = 0u; pad < MAX_GAMEPADS; ++pad)
      if (Reads(pad) && (synthetic_pads[pad].buttons[index] || GamepadButtonDown(pad, button)))
        return true;
    return false;
  }

  [[nodiscard]] f32 RawAxis(u32 pad, GamepadAxis axis) const {
    return synthetic_pads[pad].active ? synthetic_pads[pad].axes[static_cast<std::size_t>(axis)]
                                      : RawGamepadAxisValue(pad, axis);
  }

  /* The stick of the pad that deflects it furthest. */
  [[nodiscard]] glm::vec2 RawStick(GamepadAxis x, GamepadAxis y) const {
    glm::vec2 best{0.0f, 0.0f};
    for (u32 pad = 0u; pad < MAX_GAMEPADS && !IsGamepadCaptured(); ++pad) {
      if (!Reads(pad))
        continue;
      const glm::vec2 stick{RawAxis(pad, x), RawAxis(pad, y)};
      if (glm::dot(stick, stick) > glm::dot(best, best))
        best = stick;
    }
    return best;
  }

  [[nodiscard]] f32 RawTrigger(GamepadAxis axis) const {
    f32 best = 0.0f;
    for (u32 pad = 0u; pad < MAX_GAMEPADS && !IsGamepadCaptured(); ++pad)
      if (Reads(pad))
        best = std::max(best, RawAxis(pad, axis));
    return best;
  }
};
namespace {

using Json = nlohmann::json;

constexpr u32 kBindingsVersion = 1u;
constexpr std::size_t kMaxEntries = 1024u; /* actions or axes */
constexpr std::size_t kMaxBindings = 32u;  /* one list of one entry */
constexpr std::size_t kMaxNameLength = 128u;
constexpr f32 kMaxScale = 1000.0f;

struct ParsedAction {
  std::string name;
  std::string context;
  std::vector<KeyBinding> keys;
  std::vector<Buttons> buttons;
  std::vector<GamepadButton> pad_buttons;
};
struct ParsedAxis {
  std::string name;
  std::string context;
  std::vector<AxisState::KeyPair> key_pairs;
  std::vector<AxisState::PadAxis> pad_axes;
  std::vector<AxisState::MouseAxisBinding> mouse_axes;
};
struct ParsedBindings {
  std::vector<ParsedAction> actions;
  std::vector<ParsedAxis> axes;
};

[[nodiscard]] std::unexpected<Error> Invalid(std::string_view where, std::string_view problem) {
  return std::unexpected(Error{ErrorCategory::ParseFailure, std::format("{}: {}", where, problem)});
}

[[nodiscard]] VoidResult CheckObject(const Json &j, std::string_view where,
                                     std::initializer_list<std::string_view> members) {
  if (!j.is_object())
    return Invalid(where, "expected an object");
  for (const auto &[key, value] : j.items())
    if (std::ranges::find(members, std::string_view(key)) == members.end())
      return Invalid(where, std::format("unknown member '{}'", key));
  return {};
}

[[nodiscard]] Result<std::string> ReadString(const Json &object, const char *member,
                                             std::string_view where, bool required) {
  const auto it = object.find(member);
  if (it == object.end() && !required)
    return std::string();
  if (it == object.end() || !it->is_string())
    return Invalid(where, std::format("'{}' must be a string", member));
  const auto &value = it->get_ref<const std::string &>();
  if (value.size() > kMaxNameLength || (required && value.empty()))
    return Invalid(where, std::format("'{}' must be 1 to {} bytes", member, kMaxNameLength));
  return value;
}

template <typename E>
[[nodiscard]] Result<E> ReadName(const Json &j, std::string_view where, std::string_view kind) {
  if (!j.is_string())
    return Invalid(where, std::format("expected a {} name", kind));
  const auto &name = j.get_ref<const std::string &>();
  for (const EnumEntry<E> &entry : EnumReflect<E>::Entries())
    if (name == entry.name)
      return entry.value;
  return Invalid(where, std::format("unknown {} '{}'", kind, name.substr(0, kMaxNameLength)));
}

/* Calls `read(element, where)` for each element of the optional array `member`. */
template <typename Fn>
[[nodiscard]] VoidResult ReadList(const Json &object, const char *member, std::string_view where,
                                  std::size_t limit, Fn &&read) {
  const auto it = object.find(member);
  if (it == object.end())
    return {};
  const std::string list = std::format("{}{}{}", where, where.empty() ? "" : ".", member);
  if (!it->is_array())
    return Invalid(list, "expected an array");
  if (it->size() > limit)
    return Invalid(list, std::format("more than {} elements", limit));
  for (std::size_t i = 0u; i < it->size(); ++i)
    MOSAIC_TRY(read((*it)[i], std::format("{}[{}]", list, i)));
  return {};
}

[[nodiscard]] Result<f32> ReadScale(const Json &object, std::string_view where) {
  const auto it = object.find("scale");
  if (it == object.end())
    return 1.0f;
  if (!it->is_number() || !(std::fabs(it->get<f64>()) <= static_cast<f64>(kMaxScale)))
    return Invalid(where,
                   std::format("'scale' must be a number in [-{}, {}]", kMaxScale, kMaxScale));
  return it->get<f32>();
}

[[nodiscard]] VoidResult ParseAction(const Json &j, const std::string &where, ParsedAction &out) {
  MOSAIC_TRY(
      CheckObject(j, where, {"name", "context", "keys", "mouse_buttons", "gamepad_buttons"}));
  auto name = ReadString(j, "name", where, true);
  MOSAIC_TRY(name);
  auto context = ReadString(j, "context", where, false);
  MOSAIC_TRY(context);
  out.name = std::move(*name);
  out.context = std::move(*context);
  MOSAIC_TRY(ReadList(
      j, "keys", where, kMaxBindings, [&](const Json &e, const std::string &at) -> VoidResult {
        MOSAIC_TRY(CheckObject(e, at, {"key", "modifiers"}));
        if (!e.contains("key"))
          return Invalid(at, "'key' is missing");
        auto key = ReadName<Keys>(e.at("key"), at + ".key", "key");
        MOSAIC_TRY(key);
        KeyBinding binding{*key, KeyModifiers::None};
        MOSAIC_TRY(ReadList(e, "modifiers", at, kMaxBindings,
                            [&](const Json &m, const std::string &m_at) -> VoidResult {
                              auto modifier = ReadName<KeyModifiers>(m, m_at, "modifier");
                              MOSAIC_TRY(modifier);
                              binding.modifiers = binding.modifiers | *modifier;
                              return {};
                            }));
        out.keys.push_back(binding);
        return {};
      }));
  MOSAIC_TRY(ReadList(j, "mouse_buttons", where, kMaxBindings,
                      [&](const Json &e, const std::string &at) -> VoidResult {
                        auto button = ReadName<Buttons>(e, at, "mouse button");
                        MOSAIC_TRY(button);
                        out.buttons.push_back(*button);
                        return {};
                      }));
  return ReadList(j, "gamepad_buttons", where, kMaxBindings,
                  [&](const Json &e, const std::string &at) -> VoidResult {
                    auto button = ReadName<GamepadButton>(e, at, "gamepad button");
                    MOSAIC_TRY(button);
                    out.pad_buttons.push_back(*button);
                    return {};
                  });
}

[[nodiscard]] VoidResult ParseAxis(const Json &j, const std::string &where, ParsedAxis &out) {
  MOSAIC_TRY(CheckObject(j, where, {"name", "context", "keys", "gamepad_axes", "mouse_axes"}));
  auto name = ReadString(j, "name", where, true);
  MOSAIC_TRY(name);
  auto context = ReadString(j, "context", where, false);
  MOSAIC_TRY(context);
  out.name = std::move(*name);
  out.context = std::move(*context);
  MOSAIC_TRY(ReadList(j, "keys", where, kMaxBindings,
                      [&](const Json &e, const std::string &at) -> VoidResult {
                        MOSAIC_TRY(CheckObject(e, at, {"positive", "negative"}));
                        if (e.empty())
                          return Invalid(at, "needs 'positive' or 'negative'");
                        AxisState::KeyPair pair{kNoKey, kNoKey};
                        for (const auto &[member, value] : e.items()) {
                          auto key = ReadName<Keys>(value, at + "." + member, "key");
                          MOSAIC_TRY(key);
                          (member == "positive" ? pair.positive : pair.negative) = *key;
                        }
                        out.key_pairs.push_back(pair);
                        return {};
                      }));
  MOSAIC_TRY(ReadList(j, "gamepad_axes", where, kMaxBindings,
                      [&](const Json &e, const std::string &at) -> VoidResult {
                        MOSAIC_TRY(CheckObject(e, at, {"axis", "scale"}));
                        if (!e.contains("axis"))
                          return Invalid(at, "'axis' is missing");
                        auto axis =
                            ReadName<GamepadAxis>(e.at("axis"), at + ".axis", "gamepad axis");
                        MOSAIC_TRY(axis);
                        auto scale = ReadScale(e, at);
                        MOSAIC_TRY(scale);
                        out.pad_axes.push_back({*axis, *scale});
                        return {};
                      }));
  return ReadList(j, "mouse_axes", where, kMaxBindings,
                  [&](const Json &e, const std::string &at) -> VoidResult {
                    MOSAIC_TRY(CheckObject(e, at, {"axis", "scale", "invert"}));
                    if (!e.contains("axis"))
                      return Invalid(at, "'axis' is missing");
                    auto axis = ReadName<MouseAxis>(e.at("axis"), at + ".axis", "mouse axis");
                    MOSAIC_TRY(axis);
                    auto scale = ReadScale(e, at);
                    MOSAIC_TRY(scale);
                    const auto invert = e.find("invert");
                    if (invert != e.end() && !invert->is_boolean())
                      return Invalid(at, "'invert' must be a boolean");
                    out.mouse_axes.push_back(
                        {*axis, *scale, invert != e.end() && invert->get<bool>()});
                    return {};
                  });
}

[[nodiscard]] Result<ParsedBindings> ParseBindings(std::string_view text) {
  const Json root = ::mosaic::detail::ParseBoundedJson(text, 8u, 200'000u);
  if (root.is_discarded())
    return Invalid("document", "not valid JSON, or too large or deeply nested");
  MOSAIC_TRY(CheckObject(root, "document", {"version", "actions", "axes"}));
  const auto version = root.find("version");
  if (version == root.end() || !version->is_number_unsigned() ||
      version->get<u64>() != kBindingsVersion) {
    return Invalid("document", std::format("'version' must be {}", kBindingsVersion));
  }
  ParsedBindings out;
  MOSAIC_TRY(ReadList(root, "actions", "", kMaxEntries, [&](const Json &e, const std::string &at) {
    return ParseAction(e, at, out.actions.emplace_back());
  }));
  MOSAIC_TRY(ReadList(root, "axes", "", kMaxEntries, [&](const Json &e, const std::string &at) {
    return ParseAxis(e, at, out.axes.emplace_back());
  }));
  return out;
}

} /* namespace */

ActionMap::ActionMap() : state_(std::make_unique<State>()) {}
ActionMap::~ActionMap() = default;
bool ActionMap::ContextActive(u32 ctx) {
  return ctx == kGlobalContext || ctx == state_->stack.back();
}

u32 ActionMap::RegisterContext(std::string_view name) {
  if (name.empty())
    return kGlobalContext;
  if (const u32 id = FindContext(name); id != kInvalidId)
    return id;
  state_->contexts.push_back(std::string(name));
  return static_cast<u32>(state_->contexts.size() - 1);
}

u32 ActionMap::FindContext(std::string_view name) {
  if (name.empty())
    return kGlobalContext;
  const auto &v = state_->contexts;
  for (u32 i = 0; i < v.size(); ++i)
    if (v[i] == name)
      return i;
  return kInvalidId;
}

void ActionMap::SetActiveContext(u32 context) { state_->stack.back() = context; }
u32 ActionMap::ActiveContext() { return state_->stack.back(); }

void ActionMap::PushContext(u32 context) { state_->stack.push_back(context); }

bool ActionMap::PopContext() {
  auto &stack = state_->stack;
  if (stack.size() <= 1u)
    return false;
  stack.pop_back();
  return true;
}

u32 ActionMap::ContextStackDepth() { return static_cast<u32>(state_->stack.size()); }

void ActionMap::ResetContextStack() { state_->stack.assign(1u, kGlobalContext); }

u32 ActionMap::RegisterAction(std::string_view name, u32 context) {
  if (const u32 id = FindAction(name); id != kInvalidId) {
    state_->actions[id].context = context;
    return id;
  }
  ActionState st;
  st.name = std::string(name);
  st.context = context;
  state_->actions.push_back(std::move(st));
  return static_cast<u32>(state_->actions.size() - 1);
}

u32 ActionMap::RegisterAxis(std::string_view name, u32 context) {
  if (const u32 id = FindAxis(name); id != kInvalidId) {
    state_->axes[id].context = context;
    return id;
  }
  state_->axes.push_back(AxisState{std::string(name), context, {}, {}, {}, 0.0f});
  return static_cast<u32>(state_->axes.size() - 1);
}

u32 ActionMap::FindAction(std::string_view name) {
  const auto &v = state_->actions;
  for (u32 i = 0; i < v.size(); ++i)
    if (v[i].name == name)
      return i;
  return kInvalidId;
}

u32 ActionMap::FindAxis(std::string_view name) {
  const auto &v = state_->axes;
  for (u32 i = 0; i < v.size(); ++i)
    if (v[i].name == name)
      return i;
  return kInvalidId;
}

template <typename V, typename X> static void PushUnique(V &vec, const X &x) {
  if (std::find(vec.begin(), vec.end(), x) == vec.end())
    vec.push_back(x);
}

void ActionMap::BindKey(u32 action, Keys key) { BindKey(action, key, KeyModifiers::None); }

void ActionMap::BindKey(u32 action, Keys key, KeyModifiers required_modifiers) {
  if (action < state_->actions.size())
    PushUnique(state_->actions[action].keys, KeyBinding{key, required_modifiers});
}
void ActionMap::BindButton(u32 action, Buttons button) {
  if (action < state_->actions.size())
    PushUnique(state_->actions[action].buttons, button);
}
void ActionMap::BindGamepadButton(u32 action, GamepadButton button) {
  if (action < state_->actions.size())
    PushUnique(state_->actions[action].pad_buttons, button);
}
void ActionMap::BindAxisKeys(u32 axis, Keys positive, Keys negative) {
  if (axis < state_->axes.size()) {
    auto &pairs = state_->axes[axis].key_pairs;
    for (const auto &kp : pairs)
      if (kp.positive == positive && kp.negative == negative)
        return;
    pairs.push_back({positive, negative});
  }
}
void ActionMap::BindGamepadAxis(u32 axis, GamepadAxis pad_axis, f32 scale) {
  if (axis < state_->axes.size()) {
    auto &pads = state_->axes[axis].pad_axes;
    for (auto &pa : pads) {
      if (pa.axis == pad_axis) {
        pa.scale = scale;
        return;
      }
    }
    pads.push_back({pad_axis, scale});
  }
}
void ActionMap::BindMouseAxis(u32 axis, MouseAxis mouse_axis, f32 scale, bool invert) {
  if (axis >= state_->axes.size() || mouse_axis >= MouseAxis::MAX_AXES)
    return;
  auto &mice = state_->axes[axis].mouse_axes;
  for (auto &ma : mice) {
    if (ma.axis == mouse_axis) {
      ma.scale = scale;
      ma.invert = invert;
      return;
    }
  }
  mice.push_back({mouse_axis, scale, invert});
}

void ActionMap::ClearBindings() {
  for (auto &a : state_->actions) {
    a.keys.clear();
    a.buttons.clear();
    a.pad_buttons.clear();
  }
  for (auto &x : state_->axes) {
    x.key_pairs.clear();
    x.pad_axes.clear();
    x.mouse_axes.clear();
  }
}

std::vector<ActionBindingInfo> ActionMap::ListActions() {
  std::vector<ActionBindingInfo> out;
  const auto &v = state_->actions;
  out.reserve(v.size());
  for (u32 i = 0; i < v.size(); ++i)
    out.push_back({i, v[i].name, v[i].context, v[i].keys.empty() ? kNoKey : v[i].keys.front().key,
                   v[i].pad_buttons.empty() ? kNoGamepadButton : v[i].pad_buttons.front()});
  return out;
}

std::vector<AxisBindingInfo> ActionMap::ListAxes() {
  std::vector<AxisBindingInfo> out;
  const auto &axes = state_->axes;
  out.reserve(axes.size());
  for (u32 i = 0; i < axes.size(); ++i) {
    const AxisState::KeyPair keys =
        axes[i].key_pairs.empty() ? AxisState::KeyPair{kNoKey, kNoKey} : axes[i].key_pairs.front();
    out.push_back({i, axes[i].name, axes[i].context, keys.positive, keys.negative});
  }
  return out;
}

void ActionMap::SetPrimaryAxisKeyBinding(u32 axis, Keys positive, Keys negative) {
  if (axis < state_->axes.size())
    state_->axes[axis].key_pairs = {{positive, negative}};
}

void ActionMap::SetPrimaryKeyBinding(u32 action, Keys key) {
  if (action >= state_->actions.size())
    return;
  state_->actions[action].keys.clear();
  state_->actions[action].keys.push_back(KeyBinding{key, KeyModifiers::None});
}

void ActionMap::SetPrimaryGamepadButtonBinding(u32 action, GamepadButton button) {
  if (action >= state_->actions.size())
    return;
  state_->actions[action].pad_buttons.clear();
  state_->actions[action].pad_buttons.push_back(button);
}

std::string KeyDisplayName(Keys key) {
  const u16 k = static_cast<u16>(key);
  if (key == kNoKey)
    return "-";
  if (k >= static_cast<u16>(Keys::A) && k <= static_cast<u16>(Keys::Z))
    return std::string(1, static_cast<char>(k));
  if (k >= static_cast<u16>(Keys::Num0) && k <= static_cast<u16>(Keys::Num9))
    return std::string(1, static_cast<char>('0' + (k - static_cast<u16>(Keys::Num0))));
  if (k >= static_cast<u16>(Keys::F1) && k <= static_cast<u16>(Keys::F24))
    return "F" + std::to_string(1 + (k - static_cast<u16>(Keys::F1)));
  if (k >= static_cast<u16>(Keys::Numpad0) && k <= static_cast<u16>(Keys::Numpad9))
    return "Num " + std::to_string(k - static_cast<u16>(Keys::Numpad0));
  switch (key) {
  case Keys::Escape:
    return "Esc";
  case Keys::Space:
    return "Space";
  case Keys::Enter:
    return "Enter";
  case Keys::Backspace:
    return "Backspace";
  case Keys::Tab:
    return "Tab";
  case Keys::CapsLock:
    return "Caps Lock";
  case Keys::Shift:
    return "Shift";
  case Keys::Control:
    return "Ctrl";
  case Keys::Alt:
    return "Alt";
  case Keys::LShift:
    return "LShift";
  case Keys::RShift:
    return "RShift";
  case Keys::LControl:
    return "LCtrl";
  case Keys::RControl:
    return "RCtrl";
  case Keys::LAlt:
    return "LAlt";
  case Keys::RAlt:
    return "RAlt";
  case Keys::Insert:
    return "Insert";
  case Keys::Delete:
    return "Delete";
  case Keys::Home:
    return "Home";
  case Keys::End:
    return "End";
  case Keys::PageUp:
    return "Page Up";
  case Keys::PageDown:
    return "Page Down";
  case Keys::Left:
    return "Left";
  case Keys::Right:
    return "Right";
  case Keys::Up:
    return "Up";
  case Keys::Down:
    return "Down";
  default:
    break;
  }
  static constexpr char kHex[] = "0123456789ABCDEF";
  char buf[7] = {'0', 'x', '\0', '\0', '\0', '\0', '\0'};
  if (k > 0xFFu) {
    buf[2] = kHex[(k >> 12) & 0xFu];
    buf[3] = kHex[(k >> 8) & 0xFu];
    buf[4] = kHex[(k >> 4) & 0xFu];
    buf[5] = kHex[k & 0xFu];
    return std::string(buf, 6u);
  }
  buf[2] = kHex[(k >> 4) & 0xFu];
  buf[3] = kHex[k & 0xFu];
  return std::string(buf, 4u);
}

std::string GamepadButtonDisplayName(GamepadButton button) {
  switch (button) {
  case GamepadButton::A:
    return "A";
  case GamepadButton::B:
    return "B";
  case GamepadButton::X:
    return "X";
  case GamepadButton::Y:
    return "Y";
  case GamepadButton::DpadUp:
    return "D-Pad Up";
  case GamepadButton::DpadDown:
    return "D-Pad Down";
  case GamepadButton::DpadLeft:
    return "D-Pad Left";
  case GamepadButton::DpadRight:
    return "D-Pad Right";
  case GamepadButton::LeftShoulder:
    return "LB";
  case GamepadButton::RightShoulder:
    return "RB";
  case GamepadButton::LeftThumb:
    return "LS";
  case GamepadButton::RightThumb:
    return "RS";
  case GamepadButton::Start:
    return "Start";
  case GamepadButton::Back:
    return "Back";
  default:
    return "-";
  }
}

bool PollAnyPressedGamepadButton(GamepadButton &out) {
  for (u32 pad = 0u; pad < MAX_GAMEPADS; ++pad) {
    for (u8 b = 0; b < static_cast<u8>(GamepadButton::MAX_BUTTONS); ++b) {
      const auto button = static_cast<GamepadButton>(b);
      if (GamepadButtonPressed(pad, button)) {
        out = button;
        return true;
      }
    }
  }
  return false;
}

bool PollAnyPressedKey(Keys &out) {
  /* Poll concrete bindable keys while excluding Escape (reserved for cancel),
   * unassigned keycodes, and composite modifier aliases (Shift/Control/Alt)
   * that would otherwise shadow LShift/RShift/LControl/RControl/LAlt/RAlt. */
  for (u16 k = static_cast<u16>(Keys::A); k <= static_cast<u16>(Keys::Z); ++k) {
    if (IsKeyPressed(static_cast<Keys>(k))) {
      out = static_cast<Keys>(k);
      return true;
    }
  }
  for (u16 k = static_cast<u16>(Keys::Num0); k <= static_cast<u16>(Keys::Num9); ++k) {
    if (IsKeyPressed(static_cast<Keys>(k))) {
      out = static_cast<Keys>(k);
      return true;
    }
  }
  for (u16 k = static_cast<u16>(Keys::F1); k <= static_cast<u16>(Keys::F24); ++k) {
    if (IsKeyPressed(static_cast<Keys>(k))) {
      out = static_cast<Keys>(k);
      return true;
    }
  }
  for (u16 k = static_cast<u16>(Keys::Numpad0); k <= static_cast<u16>(Keys::NumpadDivide); ++k) {
    if (k == static_cast<u16>(Keys::NumpadSeparator))
      continue;
    if (IsKeyPressed(static_cast<Keys>(k))) {
      out = static_cast<Keys>(k);
      return true;
    }
  }
  static constexpr std::array<Keys, 33> kExtraKeys = {
      Keys::Space,    Keys::Tab,       Keys::Enter,      Keys::Backspace, Keys::LShift,
      Keys::RShift,   Keys::LControl,  Keys::RControl,   Keys::LAlt,      Keys::RAlt,
      Keys::Insert,   Keys::Delete,    Keys::Home,       Keys::End,       Keys::PageUp,
      Keys::PageDown, Keys::Left,      Keys::Right,      Keys::Up,        Keys::Down,
      Keys::CapsLock, Keys::NumLock,   Keys::ScrollLock, Keys::Semicolon, Keys::Equals,
      Keys::Comma,    Keys::Minus,     Keys::Period,     Keys::Slash,     Keys::Grave,
      Keys::LBracket, Keys::Backslash, Keys::RBracket,
  };
  for (const Keys k : kExtraKeys) {
    if (IsKeyPressed(k)) {
      out = k;
      return true;
    }
  }
  if (IsKeyPressed(Keys::Apostrophe)) {
    out = Keys::Apostrophe;
    return true;
  }
  return false;
}

bool ActionMap::ActionDown(u32 action) {
  return action < state_->actions.size() && state_->actions[action].down;
}
bool ActionMap::ActionPressed(u32 action) {
  if (action >= state_->actions.size())
    return false;
  const ActionState &a = state_->actions[action];
  return a.down && !a.prev;
}
bool ActionMap::ActionReleased(u32 action) {
  if (action >= state_->actions.size())
    return false;
  const ActionState &a = state_->actions[action];
  return !a.down && a.prev;
}
f32 ActionMap::ActionHeldDuration(u32 action) {
  if (action >= state_->actions.size())
    return 0.0f;
  const ActionState &a = state_->actions[action];
  return a.down ? a.held_duration : 0.0f;
}
bool ActionMap::ConsumeBufferedAction(u32 action, f32 buffer_window_seconds) {
  if (action >= state_->actions.size() || buffer_window_seconds < 0.0f)
    return false;
  ActionState &a = state_->actions[action];
  if (!ContextActive(a.context))
    return false;
  if (!a.buffered || a.buffer_age > buffer_window_seconds)
    return false;
  a.buffered = false;
  return true;
}
void detail::SyntheticInput::PressAction(ActionMap &map, u32 action, bool down) {
  if (action < map.state_->actions.size())
    map.state_->actions[action].synthetic_down = down;
}
void detail::SyntheticInput::SetGamepadAxis(ActionMap &map, GamepadAxis axis, f32 raw_value,
                                            u32 pad) {
  const std::size_t idx = static_cast<std::size_t>(axis);
  if (pad < MAX_GAMEPADS && idx < map.state_->synthetic_pads[pad].axes.size()) {
    map.state_->synthetic_pads[pad].active = true;
    map.state_->synthetic_pads[pad].axes[idx] = raw_value;
  }
}
void detail::SyntheticInput::SetGamepadButton(ActionMap &map, GamepadButton button, bool down,
                                              u32 pad) {
  const std::size_t idx = static_cast<std::size_t>(button);
  if (pad < MAX_GAMEPADS && idx < map.state_->synthetic_pads[pad].buttons.size()) {
    map.state_->synthetic_pads[pad].active = true;
    map.state_->synthetic_pads[pad].buttons[idx] = down;
  }
}
void detail::SyntheticInput::ClearGamepads(ActionMap &map) { map.state_->synthetic_pads = {}; }
VoidResult ActionMap::SetGamepad(u32 pad) {
  if (pad != kAnyGamepad && pad >= MAX_GAMEPADS) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, std::format("Gamepad slot {} is out of range", pad)});
  }
  state_->gamepad = pad;
  return {};
}
u32 ActionMap::Gamepad() const { return state_->gamepad; }
f32 ActionMap::AxisValue(u32 axis) {
  return axis < state_->axes.size() ? state_->axes[axis].value : 0.0f;
}
glm::vec2 ActionMap::ReadStick(GamepadStick stick) const {
  return stick == GamepadStick::Left ? state_->left_stick : state_->right_stick;
}
f32 ActionMap::ReadAxis(GamepadAxis axis) const {
  switch (axis) {
  case GamepadAxis::LeftX:
    return state_->left_stick.x;
  case GamepadAxis::LeftY:
    return state_->left_stick.y;
  case GamepadAxis::RightX:
    return state_->right_stick.x;
  case GamepadAxis::RightY:
    return state_->right_stick.y;
  case GamepadAxis::LeftTrigger:
    return state_->left_trigger;
  case GamepadAxis::RightTrigger:
    return state_->right_trigger;
  default:
    return 0.0f;
  }
}

void ActionMap::SetGamepadDeadzone(const GamepadDeadzoneConfig &cfg) { state_->deadzone = cfg; }

GamepadDeadzoneConfig ActionMap::GamepadDeadzone() const { return state_->deadzone; }

void ActionMap::SetDragThresholdPixels(f32 pixels) {
  state_->drag_threshold_px = pixels > 0.0f ? pixels : 0.0f;
}

f32 ActionMap::DragThresholdPixels() const { return state_->drag_threshold_px; }

MouseDragState ActionMap::MouseDrag(Buttons button) const {
  const std::size_t idx = static_cast<std::size_t>(button);
  if (idx >= state_->drags.size())
    return MouseDragState{};
  return state_->drags[idx].state;
}

bool ActionMap::IsMouseDragging(Buttons button) const {
  const std::size_t idx = static_cast<std::size_t>(button);
  if (idx >= state_->drags.size())
    return false;
  return state_->drags[idx].state.active;
}

i32 ActionMap::MouseWheelDelta() const { return state_->wheel_delta; }

i32 ActionMap::MouseHWheelDelta() const { return state_->hwheel_delta; }

f32 ApplyAxisDeadzone(f32 raw_value, const GamepadDeadzoneConfig &cfg) {
  const f32 inner = std::clamp(cfg.inner_deadzone, 0.0f, 1.0f);
  const f32 outer = std::clamp(cfg.outer_deadzone, 0.0f, 1.0f);
  const f32 exp = cfg.response_exponent > 0.0f ? cfg.response_exponent : 1.0f;
  const f32 mag = std::fabs(raw_value);
  if (mag <= inner)
    return 0.0f;
  const f32 sign = raw_value < 0.0f ? -1.0f : 1.0f;
  if (outer <= inner || mag >= outer)
    return sign;
  const f32 t = std::clamp((mag - inner) / (outer - inner), 0.0f, 1.0f);
  return sign * std::pow(t, exp);
}

glm::vec2 ApplyRadialDeadzone(const glm::vec2 &raw_stick, const GamepadDeadzoneConfig &cfg) {
  const f32 mag = std::sqrt(raw_stick.x * raw_stick.x + raw_stick.y * raw_stick.y);
  if (mag <= 0.0f)
    return glm::vec2{0.0f, 0.0f};
  const f32 inner = std::clamp(cfg.inner_deadzone, 0.0f, 1.0f);
  if (mag <= inner)
    return glm::vec2{0.0f, 0.0f};
  const f32 outer = std::clamp(cfg.outer_deadzone, 0.0f, 1.0f);
  const f32 exp = cfg.response_exponent > 0.0f ? cfg.response_exponent : 1.0f;
  f32 scaled = 1.0f;
  if (outer > inner && mag < outer) {
    const f32 t = std::clamp((mag - inner) / (outer - inner), 0.0f, 1.0f);
    scaled = std::pow(t, exp);
  }
  return (raw_stick / mag) * scaled;
}

void ActionMap::UpdateActions() { UpdateActions(1.0f / 60.0f); }

void ActionMap::UpdateActions(f32 dt_seconds) {
  const f32 dt = dt_seconds > 0.0f ? dt_seconds : 0.0f;

  auto highest_matching_mod_bits = [&](Keys key) noexcept -> int {
    int best = -1;
    for (const ActionState &other : state_->actions) {
      if (!ContextActive(other.context))
        continue;
      for (const KeyBinding &okb : other.keys) {
        if (okb.key == key && ModifiersSatisfied(okb.modifiers))
          best = std::max(best, ModifierBitCount(okb.modifiers));
      }
    }
    return best;
  };
  auto has_active_chord_for_key = [&](Keys key) noexcept -> bool {
    return highest_matching_mod_bits(key) > 0;
  };

  for (ActionState &a : state_->actions) {
    a.prev = a.down;
    const bool active = ContextActive(a.context);
    bool raw_down = false;
    if (active) {
      if (a.synthetic_down) {
        raw_down = true;
      }
      if (!raw_down)
        for (const KeyBinding &kb : a.keys)
          if (IsKeyDown(kb.key) && ModifiersSatisfied(kb.modifiers)) {
            if (ModifierBitCount(kb.modifiers) < highest_matching_mod_bits(kb.key))
              continue;
            raw_down = true;
            break;
          }
      if (!raw_down)
        for (Buttons b : a.buttons)
          if (IsButtonDown(b)) {
            raw_down = true;
            break;
          }
      if (!raw_down)
        for (GamepadButton g : a.pad_buttons)
          if (state_->PadButtonDown(g)) {
            raw_down = true;
            break;
          }
    }
    if (active && !a.was_active && raw_down && !a.synthetic_down)
      a.prev = true;
    a.was_active = active;
    a.down = raw_down;

    if (a.down) {
      a.held_duration += dt;
    } else {
      a.held_duration = 0.0f;
    }

    if (a.down && !a.prev) {
      a.buffered = true;
      a.buffer_age = 0.0f;
    } else if (a.buffered) {
      a.buffer_age += dt;
    }
  }

  /* Sample capture-aware mouse deltas and scroll wheel once per frame. */
  f32 mouse_dx = 0.0f;
  f32 mouse_dy = 0.0f;
  GetMouseDeltaF(&mouse_dx, &mouse_dy);
  state_->wheel_delta = GetMouseWheelDelta();
  state_->hwheel_delta = GetMouseHWheelDelta();

  /* Evaluate 2D gamepad sticks through the scaled radial deadzone so diagonal
     inputs are smooth and circular rather than snapping to cardinal axes. */
  const GamepadDeadzoneConfig &dz = state_->deadzone;
  state_->left_stick =
      ApplyRadialDeadzone(state_->RawStick(GamepadAxis::LeftX, GamepadAxis::LeftY), dz);
  state_->right_stick =
      ApplyRadialDeadzone(state_->RawStick(GamepadAxis::RightX, GamepadAxis::RightY), dz);
  state_->left_trigger = ApplyAxisDeadzone(state_->RawTrigger(GamepadAxis::LeftTrigger), dz);
  state_->right_trigger = ApplyAxisDeadzone(state_->RawTrigger(GamepadAxis::RightTrigger), dz);

  for (AxisState &x : state_->axes) {
    if (!ContextActive(x.context)) {
      x.value = 0.0f;
      continue;
    }
    f32 v = 0.0f;
    for (const AxisState::KeyPair &p : x.key_pairs) {
      if (IsKeyDown(p.positive) && !has_active_chord_for_key(p.positive))
        v += 1.0f;
      if (IsKeyDown(p.negative) && !has_active_chord_for_key(p.negative))
        v -= 1.0f;
    }
    for (const AxisState::PadAxis &pa : x.pad_axes)
      v += ReadAxis(pa.axis) * pa.scale;
    v = std::clamp(v, -1.0f, 1.0f);

    for (const AxisState::MouseAxisBinding &ma : x.mouse_axes) {
      f32 raw = 0.0f;
      switch (ma.axis) {
      case MouseAxis::MouseDeltaX:
        raw = mouse_dx;
        break;
      case MouseAxis::MouseDeltaY:
        raw = mouse_dy;
        break;
      case MouseAxis::MouseWheelX:
        raw = static_cast<f32>(state_->hwheel_delta);
        break;
      case MouseAxis::MouseWheelY:
        raw = static_cast<f32>(state_->wheel_delta);
        break;
      default:
        break;
      }
      const f32 sign = ma.invert ? -1.0f : 1.0f;
      v += raw * ma.scale * sign;
    }
    x.value = v;
  }

  i32 mx = 0;
  i32 my = 0;
  GetMousePosition(&mx, &my);
  const f32 threshold_sq = state_->drag_threshold_px * state_->drag_threshold_px;

  for (std::size_t bi = 0; bi < state_->drags.size(); ++bi) {
    const Buttons btn = static_cast<Buttons>(bi);
    DragTrackEntry &track = state_->drags[bi];
    if (IsButtonDown(btn)) {
      if (!track.pressed) {
        track.pressed = true;
        track.state.active = false;
        track.state.start_x = mx;
        track.state.start_y = my;
        track.state.cur_x = mx;
        track.state.cur_y = my;
        track.state.delta_x = 0;
        track.state.delta_y = 0;
      } else {
        track.state.delta_x = mx - track.state.cur_x;
        track.state.delta_y = my - track.state.cur_y;
        track.state.cur_x = mx;
        track.state.cur_y = my;
        if (!track.state.active) {
          const f32 total_dx = static_cast<f32>(mx - track.state.start_x);
          const f32 total_dy = static_cast<f32>(my - track.state.start_y);
          if ((total_dx * total_dx + total_dy * total_dy) >= threshold_sq)
            track.state.active = true;
        }
      }
    } else {
      track.pressed = false;
      track.state.active = false;
      track.state.delta_x = 0;
      track.state.delta_y = 0;
    }
  }
}

VoidResult ActionMap::SaveBindings(PathArg path) {
  const auto context_name = [this](u32 c) -> std::string {
    return c < state_->contexts.size() ? state_->contexts[c] : std::string();
  };
  std::string unnamed;
  const auto name_of = [&unnamed]<typename E>(E value, std::string_view owner) -> std::string {
    const char *name = EnumName<E>(value);
    if (!name[0] && unnamed.empty())
      unnamed =
          std::format("'{}' is bound to value {} that has no name", owner, static_cast<u32>(value));
    return name;
  };

  Json actions = Json::array();
  for (const ActionState &a : state_->actions) {
    Json keys = Json::array();
    for (const KeyBinding &kb : a.keys) {
      if (kb.key == kNoKey)
        continue;
      Json key{{"key", name_of(kb.key, a.name)}};
      for (const EnumEntry<KeyModifiers> &entry : EnumReflect<KeyModifiers>::Entries())
        if (HasModifier(kb.modifiers, entry.value))
          key["modifiers"].push_back(entry.name);
      keys.push_back(std::move(key));
    }
    Json buttons = Json::array();
    for (const Buttons b : a.buttons)
      buttons.push_back(name_of(b, a.name));
    Json pad_buttons = Json::array();
    for (const GamepadButton g : a.pad_buttons)
      if (g != kNoGamepadButton)
        pad_buttons.push_back(name_of(g, a.name));
    actions.push_back({{"name", a.name},
                       {"context", context_name(a.context)},
                       {"keys", std::move(keys)},
                       {"mouse_buttons", std::move(buttons)},
                       {"gamepad_buttons", std::move(pad_buttons)}});
  }

  Json axes = Json::array();
  for (const AxisState &x : state_->axes) {
    Json keys = Json::array();
    for (const auto &p : x.key_pairs) {
      Json pair = Json::object();
      if (p.positive != kNoKey)
        pair["positive"] = name_of(p.positive, x.name);
      if (p.negative != kNoKey)
        pair["negative"] = name_of(p.negative, x.name);
      if (!pair.empty())
        keys.push_back(std::move(pair));
    }
    const auto finite = [&](f32 scale) {
      if (!(std::fabs(scale) <= kMaxScale) && unnamed.empty())
        unnamed = std::format("'{}' has a scale outside [-{}, {}]", x.name, kMaxScale, kMaxScale);
      return scale;
    };
    Json pad_axes = Json::array();
    for (const auto &pa : x.pad_axes)
      pad_axes.push_back({{"axis", name_of(pa.axis, x.name)}, {"scale", finite(pa.scale)}});
    Json mouse_axes = Json::array();
    for (const auto &ma : x.mouse_axes)
      mouse_axes.push_back(
          {{"axis", name_of(ma.axis, x.name)}, {"scale", finite(ma.scale)}, {"invert", ma.invert}});
    axes.push_back({{"name", x.name},
                    {"context", context_name(x.context)},
                    {"keys", std::move(keys)},
                    {"gamepad_axes", std::move(pad_axes)},
                    {"mouse_axes", std::move(mouse_axes)}});
  }

  if (!unnamed.empty()) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "Saving input bindings: " + unnamed});
  }
  const Json root{
      {"version", kBindingsVersion}, {"actions", std::move(actions)}, {"axes", std::move(axes)}};
  std::string text = root.dump(2, ' ', false, Json::error_handler_t::replace);
  text += '\n';
  /* The loader's limits, so that nothing is written that it would refuse. */
  if (Result<ParsedBindings> loadable = ParseBindings(text); !loadable) {
    return std::unexpected(std::move(loadable).error().WithContext("Saving input bindings"));
  }
  if (VoidResult saved =
          platform::fs::WriteFileAtomic(path, std::as_bytes(std::span(text.data(), text.size())));
      !saved) {
    return std::unexpected(std::move(saved).error().WithContext("Saving input bindings to '" +
                                                                std::string(path.Utf8()) + "'"));
  }
  return {};
}

VoidResult ActionMap::LoadBindings(PathArg path) {
  const auto context = [&path] {
    return "Loading input bindings from '" + std::string(path.Utf8()) + "'";
  };
  std::string text;
  if (VoidResult read = platform::fs::ReadTextFile(path, &text); !read)
    return std::unexpected(std::move(read).error().WithContext(context()));
  Result<ParsedBindings> parsed = ParseBindings(text);
  if (!parsed)
    return std::unexpected(std::move(parsed).error().WithContext(context()));

  for (const ParsedAction &action : parsed->actions) {
    ActionState &old = state_->actions[RegisterAction(action.name)];
    old.keys.clear();
    old.buttons.clear();
    old.pad_buttons.clear();
  }
  for (const ParsedAxis &axis : parsed->axes) {
    AxisState &old = state_->axes[RegisterAxis(axis.name)];
    old.key_pairs.clear();
    old.pad_axes.clear();
    old.mouse_axes.clear();
  }
  for (const ParsedAction &action : parsed->actions) {
    const u32 id = RegisterAction(action.name, RegisterContext(action.context));
    for (const KeyBinding &kb : action.keys)
      BindKey(id, kb.key, kb.modifiers);
    for (const Buttons b : action.buttons)
      BindButton(id, b);
    for (const GamepadButton g : action.pad_buttons)
      BindGamepadButton(id, g);
  }
  for (const ParsedAxis &axis : parsed->axes) {
    const u32 id = RegisterAxis(axis.name, RegisterContext(axis.context));
    for (const AxisState::KeyPair &pair : axis.key_pairs)
      BindAxisKeys(id, pair.positive, pair.negative);
    for (const AxisState::PadAxis &pa : axis.pad_axes)
      BindGamepadAxis(id, pa.axis, pa.scale);
    for (const AxisState::MouseAxisBinding &ma : axis.mouse_axes)
      BindMouseAxis(id, ma.axis, ma.scale, ma.invert);
  }
  return {};
}

} /* namespace mosaic::input */
