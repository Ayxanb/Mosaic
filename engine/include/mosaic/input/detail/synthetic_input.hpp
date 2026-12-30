#pragma once

#include <mosaic/base/defines.hpp>
#include <mosaic/base/export.hpp>
#include <mosaic/input/actions.hpp>

namespace mosaic::input::detail {

/// Input for an ActionMap without a device, for tests of the engine.
struct SyntheticInput {
  MOSAIC_INPUT_API static void PressAction(ActionMap &map, u32 action, bool down);
  /// A pad with synthetic input counts as connected until ClearGamepads.
  MOSAIC_INPUT_API static void SetGamepadAxis(ActionMap &map, GamepadAxis axis, f32 raw_value,
                                              u32 pad = 0u);
  MOSAIC_INPUT_API static void SetGamepadButton(ActionMap &map, GamepadButton button, bool down,
                                                u32 pad = 0u);
  MOSAIC_INPUT_API static void ClearGamepads(ActionMap &map);
};

} // namespace mosaic::input::detail
