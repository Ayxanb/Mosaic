#include <mosaic/platform/gamepad.hpp>

#include <SDL3/SDL.h>

#include <algorithm>
#include <cstring>

namespace mosaic::input {

namespace {

struct PadSlot {
  SDL_Gamepad *handle = nullptr;
  SDL_JoystickID id = 0;
  bool connected = false;
  bool buttons[static_cast<u32>(GamepadButton::MAX_BUTTONS)]{};
  bool prev_buttons[static_cast<u32>(GamepadButton::MAX_BUTTONS)]{};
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

void EnsureGamepadInit() {
  if (g_gamepad_inited)
    return;
  if (SDL_InitSubSystem(SDL_INIT_GAMEPAD)) {
    g_gamepad_inited = true;
    int count = 0;
    SDL_JoystickID *ids = SDL_GetGamepads(&count);
    if (ids) {
      for (int i = 0; i < count; ++i) {
        for (u32 slot = 0; slot < MAX_GAMEPADS; ++slot) {
          if (!g_pads[slot].handle) {
            if (SDL_Gamepad *gp = SDL_OpenGamepad(ids[i])) {
              g_pads[slot].handle = gp;
              g_pads[slot].id = ids[i];
              g_pads[slot].connected = true;
            }
            break;
          }
        }
      }
      SDL_free(ids);
    }
  }
}

f32 NormAxis(Sint16 v) noexcept {
  return v >= 0 ? static_cast<f32>(v) / 32767.0f : static_cast<f32>(v) / 32768.0f;
}

} /* namespace */

namespace internal {

void OnSdlGamepadAdded(u32 instance_id) {
  EnsureGamepadInit();
  for (u32 i = 0; i < MAX_GAMEPADS; ++i) {
    if (g_pads[i].id == instance_id && g_pads[i].handle)
      return;
  }
  for (u32 i = 0; i < MAX_GAMEPADS; ++i) {
    if (!g_pads[i].handle) {
      if (SDL_Gamepad *gp = SDL_OpenGamepad(instance_id)) {
        g_pads[i].handle = gp;
        g_pads[i].id = instance_id;
        g_pads[i].connected = true;
      }
      return;
    }
  }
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
  for (u32 i = 0; i < MAX_GAMEPADS; ++i) {
    if (g_pads[i].id == instance_id && g_pads[i].handle) {
      SDL_CloseGamepad(g_pads[i].handle);
      g_pads[i] = PadSlot{};
      return;
    }
  }
}

} /* namespace internal */

void UpdateGamepads() {
  EnsureGamepadInit();
  if (!g_gamepad_inited)
    return;
  SDL_UpdateGamepads();

  for (u32 i = 0; i < MAX_GAMEPADS; ++i) {
    PadSlot &slot = g_pads[i];
    std::memcpy(slot.prev_buttons, slot.buttons, sizeof(slot.buttons));
    if (!slot.handle) {
      slot.connected = false;
      std::memset(slot.buttons, 0, sizeof(slot.buttons));
      continue;
    }
    slot.connected = SDL_GamepadConnected(slot.handle);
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

bool GamepadConnected(u32 pad) { return pad < MAX_GAMEPADS && g_pads[pad].connected; }

bool GamepadButtonDown(u32 pad, GamepadButton b) {
  const u32 idx = static_cast<u32>(b);
  return pad < MAX_GAMEPADS && idx < static_cast<u32>(GamepadButton::MAX_BUTTONS) &&
         g_pads[pad].connected && g_pads[pad].buttons[idx];
}

bool GamepadButtonPressed(u32 index, GamepadButton btn) {
  const u32 idx = static_cast<u32>(btn);
  return index < MAX_GAMEPADS && idx < static_cast<u32>(GamepadButton::MAX_BUTTONS) &&
         g_pads[index].connected && g_pads[index].buttons[idx] && !g_pads[index].prev_buttons[idx];
}

bool GamepadButtonReleased(u32 index, GamepadButton btn) {
  const u32 idx = static_cast<u32>(btn);
  return index < MAX_GAMEPADS && idx < static_cast<u32>(GamepadButton::MAX_BUTTONS) &&
         g_pads[index].connected && !g_pads[index].buttons[idx] && g_pads[index].prev_buttons[idx];
}

f32 RawGamepadAxisValue(u32 pad, GamepadAxis a) { return GamepadAxisValue(pad, a); }

f32 GamepadAxisValue(u32 pad, GamepadAxis a) {
  const u32 idx = static_cast<u32>(a);
  if (pad >= MAX_GAMEPADS || idx >= static_cast<u32>(GamepadAxis::MAX_AXES) ||
      !g_pads[pad].connected)
    return 0.0f;
  return g_pads[pad].axes[idx];
}

bool GamepadRumble(u32 index, f32 low_freq, f32 high_freq, u32 duration_ms) {
  if (index >= MAX_GAMEPADS || !g_pads[index].connected || !g_pads[index].handle) {
    return false;
  }
  return SDL_RumbleGamepad(g_pads[index].handle, ToRumbleU16(low_freq), ToRumbleU16(high_freq),
                           static_cast<Uint32>(duration_ms));
}

bool GamepadRumbleTriggers(u32 index, f32 left, f32 right, u32 duration_ms) {
  if (index >= MAX_GAMEPADS || !g_pads[index].connected || !g_pads[index].handle) {
    return false;
  }
  return SDL_RumbleGamepadTriggers(g_pads[index].handle, ToRumbleU16(left), ToRumbleU16(right),
                                   static_cast<Uint32>(duration_ms));
}

u32 PrimaryGamepad() {
  for (u32 i = 0; i < MAX_GAMEPADS; ++i) {
    if (g_pads[i].connected)
      return i;
  }
  return 0;
}

} /* namespace mosaic::input */
