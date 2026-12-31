#include <mosaic/platform/gamepad.hpp>

#include <SDL3/SDL.h>

#include <algorithm>
#include <cstring>
#include <iterator>

namespace mosaic::input {

namespace {

using PadButtons = bool[static_cast<u32>(GamepadButton::MAX_BUTTONS)];

struct PadSlot {
  SDL_Gamepad *handle = nullptr;
  SDL_JoystickID id = 0;
  bool connected = false;
  PadButtons buttons{};
  PadButtons prev_buttons{};
  f32 axes[static_cast<u32>(GamepadAxis::MAX_AXES)]{};
};

PadSlot g_pads[MAX_GAMEPADS]{};
bool g_gamepad_inited = false;

Uint16 ToRumbleU16(f32 v) noexcept {
  if (!(v > 0.0f))
    return 0;
  if (v >= 1.0f)
    return 65535u;
  return static_cast<Uint16>(v * 65535.0f);
}

/* Puts the controller in the first free slot, if there is one. */
void OpenPad(SDL_JoystickID id) {
  for (PadSlot &pad : g_pads) {
    if (!pad.handle) {
      if (SDL_Gamepad *gamepad = SDL_OpenGamepad(id))
        pad = {.handle = gamepad, .id = id, .connected = true};
      return;
    }
  }
}

/* The slot of a connected controller, or null. */
PadSlot *Connected(u32 index) noexcept {
  return index < MAX_GAMEPADS && g_pads[index].connected ? &g_pads[index] : nullptr;
}

bool IsSet(const PadButtons &buttons, GamepadButton button) noexcept {
  const u32 index = static_cast<u32>(button);
  return index < std::size(buttons) && buttons[index];
}

void EnsureGamepadInit() {
  if (g_gamepad_inited)
    return;
  if (SDL_InitSubSystem(SDL_INIT_GAMEPAD)) {
    g_gamepad_inited = true;
    int count = 0;
    if (SDL_JoystickID *ids = SDL_GetGamepads(&count)) {
      for (int i = 0; i < count; ++i)
        OpenPad(ids[i]);
      SDL_free(ids);
    }
  }
}

f32 NormAxis(Sint16 v) noexcept {
  return v >= 0 ? static_cast<f32>(v) / 32767.0f : static_cast<f32>(v) / 32768.0f;
}

} /* namespace */

namespace detail {

void OnSdlGamepadAdded(u32 instance_id) {
  EnsureGamepadInit();
  /* The first call opens every controller, this one included. */
  if (!std::ranges::contains(g_pads, instance_id, &PadSlot::id))
    OpenPad(instance_id);
}

void ShutdownGamepads() {
  for (auto &pad : g_pads) {
    if (pad.handle)
      SDL_CloseGamepad(pad.handle);
    pad = PadSlot{};
  }
  if (g_gamepad_inited)
    SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
  g_gamepad_inited = false;
}

void OnSdlGamepadRemoved(u32 instance_id) {
  const auto pad = std::ranges::find(g_pads, instance_id, &PadSlot::id);
  if (pad != std::end(g_pads)) {
    SDL_CloseGamepad(pad->handle);
    *pad = PadSlot{};
  }
}

} /* namespace detail */

void UpdateGamepads() {
  EnsureGamepadInit();
  if (!g_gamepad_inited)
    return;
  SDL_UpdateGamepads();

  for (PadSlot &slot : g_pads) {
    std::memcpy(slot.prev_buttons, slot.buttons, sizeof(slot.buttons));
    slot.connected = slot.handle && SDL_GamepadConnected(slot.handle);
    if (!slot.connected) {
      std::memset(slot.buttons, 0, sizeof(slot.buttons));
      std::memset(slot.axes, 0, sizeof(slot.axes));
      continue;
    }

    auto b = [&](SDL_GamepadButton btn) { return SDL_GetGamepadButton(slot.handle, btn); };
    slot.buttons[static_cast<u32>(GamepadButton::A)] = b(SDL_GAMEPAD_BUTTON_SOUTH);
    slot.buttons[static_cast<u32>(GamepadButton::B)] = b(SDL_GAMEPAD_BUTTON_EAST);
    slot.buttons[static_cast<u32>(GamepadButton::X)] = b(SDL_GAMEPAD_BUTTON_WEST);
    slot.buttons[static_cast<u32>(GamepadButton::Y)] = b(SDL_GAMEPAD_BUTTON_NORTH);
    slot.buttons[static_cast<u32>(GamepadButton::DpadUp)] = b(SDL_GAMEPAD_BUTTON_DPAD_UP);
    slot.buttons[static_cast<u32>(GamepadButton::DpadDown)] = b(SDL_GAMEPAD_BUTTON_DPAD_DOWN);
    slot.buttons[static_cast<u32>(GamepadButton::DpadLeft)] = b(SDL_GAMEPAD_BUTTON_DPAD_LEFT);
    slot.buttons[static_cast<u32>(GamepadButton::DpadRight)] = b(SDL_GAMEPAD_BUTTON_DPAD_RIGHT);
    slot.buttons[static_cast<u32>(GamepadButton::LeftShoulder)] =
        b(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER);
    slot.buttons[static_cast<u32>(GamepadButton::RightShoulder)] =
        b(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER);
    slot.buttons[static_cast<u32>(GamepadButton::LeftThumb)] = b(SDL_GAMEPAD_BUTTON_LEFT_STICK);
    slot.buttons[static_cast<u32>(GamepadButton::RightThumb)] = b(SDL_GAMEPAD_BUTTON_RIGHT_STICK);
    slot.buttons[static_cast<u32>(GamepadButton::Start)] = b(SDL_GAMEPAD_BUTTON_START);
    slot.buttons[static_cast<u32>(GamepadButton::Back)] = b(SDL_GAMEPAD_BUTTON_BACK);

    /* Expose raw normalized axes; ActionMap applies deadzone once. */
    slot.axes[static_cast<u32>(GamepadAxis::LeftX)] =
        NormAxis(SDL_GetGamepadAxis(slot.handle, SDL_GAMEPAD_AXIS_LEFTX));
    slot.axes[static_cast<u32>(GamepadAxis::LeftY)] =
        -NormAxis(SDL_GetGamepadAxis(slot.handle, SDL_GAMEPAD_AXIS_LEFTY));
    slot.axes[static_cast<u32>(GamepadAxis::RightX)] =
        NormAxis(SDL_GetGamepadAxis(slot.handle, SDL_GAMEPAD_AXIS_RIGHTX));
    slot.axes[static_cast<u32>(GamepadAxis::RightY)] =
        -NormAxis(SDL_GetGamepadAxis(slot.handle, SDL_GAMEPAD_AXIS_RIGHTY));
    slot.axes[static_cast<u32>(GamepadAxis::LeftTrigger)] = std::clamp(
        NormAxis(SDL_GetGamepadAxis(slot.handle, SDL_GAMEPAD_AXIS_LEFT_TRIGGER)), 0.0f, 1.0f);
    slot.axes[static_cast<u32>(GamepadAxis::RightTrigger)] = std::clamp(
        NormAxis(SDL_GetGamepadAxis(slot.handle, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER)), 0.0f, 1.0f);
  }
}

bool GamepadConnected(u32 pad) { return Connected(pad) != nullptr; }

bool GamepadButtonDown(u32 pad, GamepadButton b) {
  const PadSlot *slot = Connected(pad);
  return slot && IsSet(slot->buttons, b);
}

bool GamepadButtonPressed(u32 index, GamepadButton btn) {
  const PadSlot *slot = Connected(index);
  return slot && IsSet(slot->buttons, btn) && !IsSet(slot->prev_buttons, btn);
}

bool GamepadButtonReleased(u32 index, GamepadButton btn) {
  const PadSlot *slot = Connected(index);
  return slot && !IsSet(slot->buttons, btn) && IsSet(slot->prev_buttons, btn);
}

f32 RawGamepadAxisValue(u32 pad, GamepadAxis a) { return GamepadAxisValue(pad, a); }

f32 GamepadAxisValue(u32 pad, GamepadAxis a) {
  const PadSlot *slot = Connected(pad);
  const u32 axis = static_cast<u32>(a);
  return slot && axis < std::size(slot->axes) ? slot->axes[axis] : 0.0f;
}

bool GamepadRumble(u32 index, f32 low_freq, f32 high_freq, u32 duration_ms) {
  const PadSlot *slot = Connected(index);
  return slot && SDL_RumbleGamepad(slot->handle, ToRumbleU16(low_freq), ToRumbleU16(high_freq),
                                   duration_ms);
}

bool GamepadRumbleTriggers(u32 index, f32 left, f32 right, u32 duration_ms) {
  const PadSlot *slot = Connected(index);
  return slot && SDL_RumbleGamepadTriggers(slot->handle, ToRumbleU16(left), ToRumbleU16(right),
                                           duration_ms);
}

u32 PrimaryGamepad() {
  for (u32 i = 0; i < MAX_GAMEPADS; ++i) {
    if (Connected(i))
      return i;
  }
  return 0;
}

} /* namespace mosaic::input */
