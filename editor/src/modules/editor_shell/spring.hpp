#pragma once

#include <mosaic/base/defines.hpp>

namespace mosaic::editor {

/// A damped spring with a mass of 1, by default one that arrives without passing its target. Its
/// path depends on elapsed time only, not on how that time is divided into frames.
struct Spring {
  f32 stiffness = 280.0f;
  f32 damping = 33.5f;
  f32 value = 0.0f;
  f32 velocity = 0.0f;

  /// Moves `value` towards `target`. Comes to rest exactly on it.
  void Update(f32 target, f32 delta_seconds) noexcept;
  [[nodiscard]] bool AtRest(f32 target) const noexcept {
    return value == target && velocity == 0.0f;
  }
};

} // namespace mosaic::editor
