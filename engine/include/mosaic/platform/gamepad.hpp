#pragma once

#include <mosaic/base/defines.hpp>

namespace mosaic::input {

enum class GamepadButton : u8 {
  A,
  B,
  X,
  Y,
  DpadUp,
  DpadDown,
  DpadLeft,
  DpadRight,
  LeftShoulder,
  RightShoulder,
  LeftThumb,
  RightThumb,
  Start,
  Back,
  MAX_BUTTONS,
};

/// Sticks are in [-1, 1] with +y up, triggers in [0, 1]; no deadzone is applied.
enum class GamepadAxis : u8 {
  LeftX,
  LeftY, // [-1, 1], raw normalized
  RightX,
  RightY, // [-1, 1], raw normalized
  LeftTrigger,
  RightTrigger, // [0, 1]
  MAX_AXES,
};

constexpr u32 MAX_GAMEPADS = 4;

/// Snapshots all controllers; the input module calls it once per frame on the main thread. Without
/// a driver or pad every slot reads as disconnected.
MOSAIC_PLATFORM_API void UpdateGamepads();

MOSAIC_PLATFORM_API bool GamepadConnected(u32 pad);
MOSAIC_PLATFORM_API bool GamepadButtonDown(u32 pad, GamepadButton b);
/// True on the first snapshot with the button down.
MOSAIC_PLATFORM_API bool GamepadButtonPressed(u32 index, GamepadButton btn);
/// True on the first snapshot with the button up again.
MOSAIC_PLATFORM_API bool GamepadButtonReleased(u32 index, GamepadButton btn);
/// Same value as GamepadAxisValue; neither applies a deadzone.
MOSAIC_PLATFORM_API f32 RawGamepadAxisValue(u32 pad, GamepadAxis a);
MOSAIC_PLATFORM_API f32 GamepadAxisValue(u32 pad, GamepadAxis a);

/// Rumbles the two motors at strengths in [0, 1] for duration_ms; zero strengths stop it. Returns
/// false if unavailable.
MOSAIC_PLATFORM_API bool GamepadRumble(u32 index, f32 low_freq, f32 high_freq, u32 duration_ms);
/// GamepadRumble for trigger motors.
MOSAIC_PLATFORM_API bool GamepadRumbleTriggers(u32 index, f32 left, f32 right, u32 duration_ms);

/// Lowest connected slot, or 0 when none is connected.
MOSAIC_PLATFORM_API u32 PrimaryGamepad();

} // namespace mosaic::input
