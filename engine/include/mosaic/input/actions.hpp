#pragma once

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <glm/glm.hpp>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/base/path_arg.hpp>
#include <mosaic/platform/gamepad.hpp>
#include <mosaic/platform/input.hpp>

namespace mosaic::input {

constexpr u32 kInvalidId = ~0u;
/// Context whose actions and axes are always active.
constexpr u32 kGlobalContext = 0u;
/// ActionMap::SetGamepad value that reads every connected controller.
inline constexpr u32 kAnyGamepad = ~0u;
inline constexpr Keys kNoKey = static_cast<Keys>(0xFFFFu);
inline constexpr GamepadButton kNoGamepadButton = GamepadButton::MAX_BUTTONS;

/// Bitmask of required keyboard modifiers for chorded key bindings.
enum class KeyModifiers : u8 {
  None = 0u,
  Shift = 1u << 0,
  Control = 1u << 1,
  Alt = 1u << 2,
};

[[nodiscard]] constexpr KeyModifiers operator|(KeyModifiers a, KeyModifiers b) noexcept {
  return static_cast<KeyModifiers>(static_cast<u8>(a) | static_cast<u8>(b));
}

[[nodiscard]] constexpr KeyModifiers operator&(KeyModifiers a, KeyModifiers b) noexcept {
  return static_cast<KeyModifiers>(static_cast<u8>(a) & static_cast<u8>(b));
}

[[nodiscard]] constexpr bool HasModifier(KeyModifiers mask, KeyModifiers flag) noexcept {
  return (static_cast<u8>(mask) & static_cast<u8>(flag)) == static_cast<u8>(flag);
}

/// 2D gamepad analog stick pair evaluated with a scaled radial deadzone.
enum class GamepadStick : u8 {
  Left,
  Right,
};

/// Per-frame mouse delta and scroll wheel axes bindable to ActionMap axes.
enum class MouseAxis : u8 {
  MouseDeltaX,
  MouseDeltaY,
  MouseWheelX,
  MouseWheelY,
  MAX_AXES,
};

/// Per-button mouse drag state tracked across frames once cursor movement exceeds
/// ActionMap::DragThresholdPixels().
struct MouseDragState {
  bool active = false;
  i32 start_x = 0;
  i32 start_y = 0;
  i32 cur_x = 0;
  i32 cur_y = 0;
  i32 delta_x = 0;
  i32 delta_y = 0;
};

struct ActionBindingInfo {
  u32 id;
  std::string name;
  u32 context;
  Keys primary_key;
  GamepadButton primary_pad_button;
};
struct AxisBindingInfo {
  u32 id;
  std::string name;
  u32 context;
  Keys positive_key;
  Keys negative_key;
};
/// Deadzone as fractions of full deflection: below inner reads 0, above outer reads 1, and the span
/// between is raised to response_exponent.
struct GamepadDeadzoneConfig {
  f32 inner_deadzone = 0.15f;
  f32 outer_deadzone = 0.95f;
  f32 response_exponent = 1.5f;
};
[[nodiscard]] MOSAIC_INPUT_API std::string KeyDisplayName(Keys key);
[[nodiscard]] MOSAIC_INPUT_API std::string GamepadButtonDisplayName(GamepadButton button);
/// First bindable key that went down this frame, for rebinding screens. Escape and the
/// side-agnostic Shift, Control and Alt are never reported.
MOSAIC_INPUT_API bool PollAnyPressedKey(Keys &out);
/// First gamepad button that went down this frame, on any pad.
MOSAIC_INPUT_API bool PollAnyPressedGamepadButton(GamepadButton &out);
/// Deadzone for a single axis, preserving sign.
MOSAIC_INPUT_API f32 ApplyAxisDeadzone(f32 raw_value, const GamepadDeadzoneConfig &cfg);
/// Deadzone on a stick's magnitude, preserving direction.
MOSAIC_INPUT_API glm::vec2 ApplyRadialDeadzone(const glm::vec2 &raw_stick,
                                               const GamepadDeadzoneConfig &cfg);

/// Named actions and axes bound to keys, mouse and gamepads, grouped into a stack of contexts: only
/// the global context and the one on top are active. Main thread only. Values change only in
/// UpdateActions, which the input module calls each frame. Ids are indices into this map; unknown
/// ids read as inactive and binding them does nothing.
class ActionMap {
public:
  MOSAIC_INPUT_API ActionMap();
  MOSAIC_INPUT_API ~ActionMap();
  /// Id of the named context, creating it if needed; an empty name is the global context.
  MOSAIC_INPUT_API u32 RegisterContext(std::string_view name);
  /// kInvalidId if there is no such context.
  MOSAIC_INPUT_API u32 FindContext(std::string_view name);
  /// Replaces the context on top of the stack.
  MOSAIC_INPUT_API void SetActiveContext(u32 context);
  [[nodiscard]] MOSAIC_INPUT_API u32 ActiveContext();
  MOSAIC_INPUT_API void PushContext(u32 context);
  /// False, and no change, at the bottom of the stack.
  MOSAIC_INPUT_API bool PopContext();
  [[nodiscard]] MOSAIC_INPUT_API u32 ContextStackDepth();
  MOSAIC_INPUT_API void ResetContextStack();
  /// Id of the named action, creating it if needed. Registering an existing name moves it to
  /// `context`, so the default argument moves it to the global context.
  MOSAIC_INPUT_API u32 RegisterAction(std::string_view name, u32 context = kGlobalContext);
  /// RegisterAction for axes; actions and axes have separate name spaces.
  MOSAIC_INPUT_API u32 RegisterAxis(std::string_view name, u32 context = kGlobalContext);
  /// kInvalidId if not registered.
  MOSAIC_INPUT_API u32 FindAction(std::string_view name);
  MOSAIC_INPUT_API u32 FindAxis(std::string_view name);
  MOSAIC_INPUT_API void BindKey(u32 action, Keys key);
  /// Adds a chord. While it is held, unmodified bindings of the same key in active contexts are
  /// suppressed.
  MOSAIC_INPUT_API void BindKey(u32 action, Keys key, KeyModifiers required_modifiers);
  MOSAIC_INPUT_API void BindButton(u32 action, Buttons button);
  MOSAIC_INPUT_API void BindGamepadButton(u32 action, GamepadButton button);
  MOSAIC_INPUT_API void BindAxisKeys(u32 axis, Keys positive, Keys negative);
  /// Rebinding a pad axis replaces its scale.
  MOSAIC_INPUT_API void BindGamepadAxis(u32 axis, GamepadAxis pad_axis, f32 scale = 1.0f);
  MOSAIC_INPUT_API void BindMouseAxis(u32 axis, MouseAxis mouse_axis, f32 scale = 1.0f,
                                      bool invert = false);
  /// Removes every binding but keeps actions, axes and contexts.
  MOSAIC_INPUT_API void ClearBindings();
  MOSAIC_INPUT_API std::vector<ActionBindingInfo> ListActions();
  /// With the keys of each axis's first pair, or kNoKey.
  [[nodiscard]] MOSAIC_INPUT_API std::vector<AxisBindingInfo> ListAxes();
  /// Replaces all key bindings of the action with one unmodified key.
  MOSAIC_INPUT_API void SetPrimaryKeyBinding(u32 action, Keys key);
  /// Replaces all key pairs of the axis with one; gamepad and mouse bindings stay.
  MOSAIC_INPUT_API void SetPrimaryAxisKeyBinding(u32 axis, Keys positive, Keys negative);
  /// Replaces all gamepad button bindings of the action.
  MOSAIC_INPUT_API void SetPrimaryGamepadButtonBinding(u32 action, GamepadButton button);
  MOSAIC_INPUT_API bool ActionDown(u32 action);
  MOSAIC_INPUT_API bool ActionPressed(u32 action);
  MOSAIC_INPUT_API bool ActionReleased(u32 action);
  /// Seconds the action has been down; 0 when up.
  MOSAIC_INPUT_API f32 ActionHeldDuration(u32 action);
  /// True once for a press no older than `buffer_window_seconds`, even if already released;
  /// consuming it clears it. False while the action's context is inactive.
  MOSAIC_INPUT_API bool ConsumeBufferedAction(u32 action, f32 buffer_window_seconds);
  MOSAIC_INPUT_API void InjectSyntheticActionPressForTest(u32 action, bool down);
  /// A pad with injected input counts as connected until cleared.
  MOSAIC_INPUT_API void InjectSyntheticGamepadAxisForTest(GamepadAxis axis, f32 raw_value,
                                                          u32 pad = 0u);
  MOSAIC_INPUT_API void InjectSyntheticGamepadButtonForTest(GamepadButton button, bool down,
                                                            u32 pad = 0u);
  MOSAIC_INPUT_API void ClearSyntheticGamepadsForTest();
  /// Key and pad contributions are clamped to [-1, 1]; mouse contributions are then added
  /// unclamped, so bound mouse axes return per-frame deltas times their scale.
  MOSAIC_INPUT_API f32 AxisValue(u32 axis);
  /// Stick after the radial deadzone, +y up, ignoring contexts.
  [[nodiscard]] MOSAIC_INPUT_API glm::vec2 ReadStick(GamepadStick stick) const;
  /// Stick or trigger value after deadzones.
  [[nodiscard]] MOSAIC_INPUT_API f32 ReadAxis(GamepadAxis axis) const;
  /// Which controller this map reads: a slot below MAX_GAMEPADS (one map per local player) or
  /// kAnyGamepad, the default. With kAnyGamepad a button is down when it is down on any pad, each
  /// stick comes from the pad deflecting it furthest and each trigger is the largest value. Fails
  /// with InvalidArgument for other values.
  [[nodiscard]] MOSAIC_INPUT_API VoidResult SetGamepad(u32 pad);
  [[nodiscard]] MOSAIC_INPUT_API u32 Gamepad() const;
  MOSAIC_INPUT_API void SetGamepadDeadzone(const GamepadDeadzoneConfig &cfg);
  [[nodiscard]] MOSAIC_INPUT_API GamepadDeadzoneConfig GamepadDeadzone() const;

  /// Mouse drag tracking (capture-aware) and per-frame scroll wheel helpers.
  MOSAIC_INPUT_API void SetDragThresholdPixels(f32 pixels);
  [[nodiscard]] MOSAIC_INPUT_API f32 DragThresholdPixels() const;
  /// Drag positions and deltas are in window pixels.
  [[nodiscard]] MOSAIC_INPUT_API MouseDragState MouseDrag(Buttons button = Buttons::Left) const;
  [[nodiscard]] MOSAIC_INPUT_API bool IsMouseDragging(Buttons button = Buttons::Left) const;
  [[nodiscard]] MOSAIC_INPUT_API i32 MouseWheelDelta() const;
  [[nodiscard]] MOSAIC_INPUT_API i32 MouseHWheelDelta() const;

  /// Writes bindings as versioned JSON, atomically, with keys, buttons and axes by name. Fails with
  /// InvalidArgument, writing nothing, if a bound value has no name or a scale is out of range, and
  /// with the loader's error if LoadBindings would reject the file (a name or list over its limit).
  [[nodiscard]] MOSAIC_INPUT_API VoidResult SaveBindings(PathArg path);
  /// Replaces the bindings of the actions and axes that the file names, registering any that are
  /// new. The others keep theirs, so an action added by a game update works with an older file.
  /// The whole file is validated first: unknown members or names, out-of-range values and oversized
  /// lists are errors that name the offending element. On failure (FileNotFound when nothing was
  /// saved yet) the current bindings are kept.
  [[nodiscard]] MOSAIC_INPUT_API VoidResult LoadBindings(PathArg path);
  /// UpdateActions assuming a 60 Hz frame.
  MOSAIC_INPUT_API void UpdateActions();
  /// Samples devices once; call once per frame after platform events. `dt_seconds` drives held
  /// durations and input buffering.
  MOSAIC_INPUT_API void UpdateActions(f32 dt_seconds);
  /// Two axes as a vector no longer than 1.
  MOSAIC_INLINE glm::vec2 MoveAxis2(u32 axis_x, u32 axis_y) {
    glm::vec2 v{AxisValue(axis_x), AxisValue(axis_y)};
    const f32 len = glm::length(v);
    return len > 1.0f ? v / len : v;
  }

private:
  struct State;
  std::unique_ptr<State> state_;
  bool ContextActive(u32 ctx);
};

struct ActionSet {
  ActionMap &map;
  MOSAIC_INLINE u32 Action(const char *name) { return map.RegisterAction(name); }
  MOSAIC_INLINE u32 Axis(const char *name) { return map.RegisterAxis(name); }
};

/// Chaining helper that registers in the global context and binds.
struct InputMap {
  ActionMap &map;
  MOSAIC_INLINE InputMap &Action(const char *name, Keys key) {
    map.BindKey(map.RegisterAction(name), key);
    return *this;
  }
  MOSAIC_INLINE InputMap &Action(const char *name, Keys key, KeyModifiers mods) {
    map.BindKey(map.RegisterAction(name), key, mods);
    return *this;
  }
  MOSAIC_INLINE InputMap &Axis(const char *name, Keys positive, Keys negative) {
    map.BindAxisKeys(map.RegisterAxis(name), positive, negative);
    return *this;
  }
  MOSAIC_INLINE InputMap &GamepadButton(const char *name, GamepadButton button) {
    map.BindGamepadButton(map.RegisterAction(name), button);
    return *this;
  }
  MOSAIC_INLINE InputMap &GamepadAxis(const char *name, GamepadAxis axis, f32 scale = 1.0f) {
    map.BindGamepadAxis(map.RegisterAxis(name), axis, scale);
    return *this;
  }
  MOSAIC_INLINE InputMap &MouseAxis(const char *name, input::MouseAxis axis, f32 scale = 1.0f,
                                    bool invert = false) {
    map.BindMouseAxis(map.RegisterAxis(name), axis, scale, invert);
    return *this;
  }
};

/// Action looked up by name on first use and cached. `name` and the map must outlive the reference.
struct ActionRef {
  ActionMap &map;
  const char *name;
  u32 id = kInvalidId;

  explicit ActionRef(ActionMap &owner, const char *n) : map(owner), name(n) {}

  MOSAIC_INLINE u32 Id() {
    if (id == kInvalidId && name)
      id = map.FindAction(name);
    return id;
  }
  MOSAIC_INLINE bool Down() { return map.ActionDown(Id()); }
  MOSAIC_INLINE bool Pressed() { return map.ActionPressed(Id()); }
  MOSAIC_INLINE bool Released() { return map.ActionReleased(Id()); }
  MOSAIC_INLINE f32 HeldDuration() { return map.ActionHeldDuration(Id()); }
  MOSAIC_INLINE bool ConsumeBuffered(f32 window_sec) {
    return map.ConsumeBufferedAction(Id(), window_sec);
  }
};

/// ActionRef for axes.
struct AxisRef {
  ActionMap &map;
  const char *name;
  u32 id = kInvalidId;

  explicit AxisRef(ActionMap &owner, const char *n) : map(owner), name(n) {}

  MOSAIC_INLINE u32 Id() {
    if (id == kInvalidId && name)
      id = map.FindAxis(name);
    return id;
  }
  MOSAIC_INLINE f32 Value() { return map.AxisValue(Id()); }
};

} // namespace mosaic::input